package dev.myfm

import android.content.Context
import android.graphics.*
import android.graphics.pdf.PdfRenderer
import android.media.MediaMetadataRetriever
import android.media.ThumbnailUtils
import android.os.Build
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.util.LruCache
import android.util.Size
import android.widget.ImageView
import androidx.core.graphics.drawable.toBitmap
import kotlinx.coroutines.*
import java.io.DataInputStream
import java.io.File
import java.nio.ByteBuffer
import java.util.zip.ZipFile
import kotlin.math.roundToInt

/** Main-thread bindings. Each row sets its fallback glyph before binding. */
internal class Thumbnails(context: Context, private val scope: CoroutineScope) {
    private val appContext = context.applicationContext
    private val colors = context.palette()
    private val side = (40 * context.resources.displayMetrics.density).roundToInt().coerceIn(40,192)
    private val size = Size(side,side)
    private val workers = Dispatchers.IO.limitedParallelism(2)
    private data class Key(val source: Any, val bytes: Long, val modified: Long = 0)
    private class Request(val key: Key) {
        val views = mutableSetOf<ImageView>()
        val signal = CancellationSignal()
        lateinit var job: Job
    }
    private val bindings = mutableMapOf<ImageView,Request>()
    private val pending = mutableMapOf<Key,Request>()
    private val cache = object : LruCache<Key,Bitmap>(6 * 1024 * 1024) {
        override fun sizeOf(key: Key, value: Bitmap) = value.allocationByteCount
    }

    fun clear(view: ImageView) {
        val request = bindings.remove(view) ?: return
        request.views.remove(view)
        if (request.views.isEmpty()) {
            pending.remove(request.key)
            request.job.cancel()
            request.signal.cancel()
        }
    }

    fun invalidate() {
        bindings.keys.toList().forEach(::clear)
        cache.evictAll()
    }

    fun bind(view: ImageView, entry: Entry? = null, app: AppUsage? = null, remote: RemoteEntry? = null) {
        clear(view)
        when {
            remote != null -> {
                if (remote.directory || remote.flags and DocumentsContract.Document.FLAG_SUPPORTS_THUMBNAIL == 0) return
                load(view,Key(remote.uri,remote.size)) { signal ->
                    if (Build.VERSION.SDK_INT >= 29) appContext.contentResolver.loadThumbnail(remote.uri,size,signal)
                    else DocumentsContract.getDocumentThumbnail(appContext.contentResolver,remote.uri,Point(side,side),signal)
                }
            }
            app != null -> load(view,Key(app.id,app.bytes - app.data)) {
                appContext.packageManager.getApplicationIcon(app.id).toBitmap(side,side)
            }
            entry != null && !entry.directory -> {
                val file = entry.file
                val key = Key(file,entry.size,entry.modified)
                val type = Preview.mime(file)
                when {
                    type.startsWith("image/") -> load(view,key) { image(ImageDecoder.createSource(file)) }
                    type.startsWith("video/") -> load(view,key) { video(file,it) }
                    type == "application/pdf" -> load(view,key) { pdf(file) }
                    file.extension.equals("apk",true) -> load(view,key) { apk(file) }
                    file.extension.lowercase() in office -> load(view,key) { embedded(file) }
                    type.startsWith("text/") -> load(view,key) { text(file) }
                }
            }
        }
    }

    private fun load(view: ImageView, key: Key, decode: (CancellationSignal) -> Bitmap?) {
        cache.get(key)?.let { view.setImageBitmap(it); return }
        val request = pending[key] ?: Request(key)
        request.views.add(view)
        bindings[view] = request
        if (pending.put(key,request) != null) return
        request.job = scope.launch {
            val bitmap = try {
                withContext(workers) {
                    ensureActive()
                    if (key.source is File && !key.source.isFile) null else decode(request.signal)
                }
            } catch (e: CancellationException) {
                throw e
            } catch (_: Exception) { null }
            if (pending[key] !== request) return@launch
            pending.remove(key)
            if (bitmap != null) cache.put(key,bitmap)
            for (target in request.views) {
                bindings.remove(target)
                if (bitmap != null) target.setImageBitmap(bitmap)
            }
        }
    }

    private fun image(source: ImageDecoder.Source) = ImageDecoder.decodeBitmap(source) { decoder, info, _ ->
        val largest = maxOf(info.size.width,info.size.height)
        if (largest > side) {
            val scale = side.toFloat() / largest
            decoder.setTargetSize((info.size.width*scale).roundToInt().coerceAtLeast(1),
                (info.size.height*scale).roundToInt().coerceAtLeast(1))
        }
    }

    private fun video(file: File, signal: CancellationSignal): Bitmap? {
        if (Build.VERSION.SDK_INT >= 29) return ThumbnailUtils.createVideoThumbnail(file,size,signal)
        val reader = MediaMetadataRetriever()
        return try {
            reader.setDataSource(file.path)
            reader.getScaledFrameAtTime(-1,MediaMetadataRetriever.OPTION_CLOSEST_SYNC,side,side)
        } finally { reader.release() }
    }

    private fun pdf(file: File) = ParcelFileDescriptor.open(file,ParcelFileDescriptor.MODE_READ_ONLY).use { fd ->
        PdfRenderer(fd).use { renderer ->
            renderer.openPage(0).use { page ->
                val scale = side.toFloat() / maxOf(page.width,page.height)
                Bitmap.createBitmap((page.width*scale).roundToInt().coerceAtLeast(1),
                    (page.height*scale).roundToInt().coerceAtLeast(1),Bitmap.Config.ARGB_8888).apply {
                    eraseColor(Color.WHITE)
                    page.render(this,null,null,PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
                }
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun apk(file: File): Bitmap? {
        val pm = appContext.packageManager
        val info = pm.getPackageArchiveInfo(file.path,0)?.applicationInfo ?: return null
        info.sourceDir = file.path
        info.publicSourceDir = file.path
        return info.loadIcon(pm).toBitmap(side,side)
    }

    private val office = setOf("docx","xlsx","pptx","odt","ods","odp")
    private fun embedded(file: File): Bitmap? = ZipFile(file).use { zip ->
        val item = zip.getEntry("Thumbnails/thumbnail.png") ?: zip.getEntry("docProps/thumbnail.jpeg")
            ?: zip.getEntry("docProps/thumbnail.png") ?: return null
        if (item.size !in 1L..1048576L) return null
        val bytes = ByteArray(item.size.toInt())
        DataInputStream(zip.getInputStream(item)).use { it.readFully(bytes) }
        image(ImageDecoder.createSource(ByteBuffer.wrap(bytes)))
    }

    private fun text(file: File): Bitmap? {
        val chars = CharArray(512)
        val n = file.bufferedReader().use { it.read(chars) }
        if (n <= 0) return null
        val bitmap = Bitmap.createBitmap(side*3/4,side,Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bitmap)
        canvas.drawColor(colors.surfaceVariant)
        val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = side/14f; color = colors.onSurfaceVariant }
        String(chars,0,n).lineSequence().take(10).forEachIndexed { i, line ->
            canvas.drawText(line,side*.04f,(i+1.4f)*side/12f,paint)
        }
        return bitmap
    }
}
