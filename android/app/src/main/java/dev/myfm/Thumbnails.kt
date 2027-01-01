package dev.myfm

import android.content.Context
import android.graphics.*
import android.graphics.pdf.PdfRenderer
import android.media.MediaMetadataRetriever
import android.media.ThumbnailUtils
import android.os.Build
import android.os.SystemClock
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
internal class Thumbnails(context: Context, private val scope: CoroutineScope,
                          private val linkedFolders: dev.myfm.centeral.Folders =
                              dev.myfm.centeral.Centeral(context.applicationContext)) {
    private val appContext = context.applicationContext
    private val colors = context.palette()
    private val side = (40 * context.resources.displayMetrics.density).roundToInt().coerceIn(40,192)
    private val size = Size(side,side)
    private val workers = Dispatchers.IO.limitedParallelism(2)
    // Linked hosts admit one decoder with no waiting queue. Keep their demand
    // serial, without occupying either local decode lane or a dedicated thread.
    private val linkedWorker by lazy(LazyThreadSafetyMode.NONE) { Dispatchers.IO.limitedParallelism(1) }
    private data class Key(val source: Any, val bytes: Long, val modified: Long = 0, val version:String?=null)
    // Package install source changes with replacement; usage/stat changes are not icon changes.
    private data class InstalledIcon(val packageName: String, val sourceDir: String)
    private class Request(val key: Key) {
        val views = mutableSetOf<ImageView>()
        val signal = CancellationSignal()
        @Volatile var started = false
        lateinit var job: Job
    }
    private val bindings = mutableMapOf<ImageView,Request>()
    private val pending = mutableMapOf<Key,Request>()
    private val misses = LruCache<Key,Long>(512)
    private val cache = object : LruCache<Key,Bitmap>(6 * 1024 * 1024) {
        override fun sizeOf(key: Key, value: Bitmap) = value.allocationByteCount
    }

    fun clear(view: ImageView) {
        val request = bindings.remove(view) ?: return
        request.views.remove(view)
        if (request.views.isEmpty()) {
            pending.remove(request.key)
            request.job.cancel()
            // A queued decoder has no listener. Cancel it inline without posting
            // one IO task per recycled offscreen row. Once started, cancellation
            // can enter a provider and must leave the UI thread.
            if (request.started) request.signal.cancelProvider() else request.signal.cancel()
        }
    }

    fun invalidate() {
        bindings.keys.toList().forEach(::clear)
        cache.evictAll()
        misses.evictAll()
    }

    /** Media-preview preference changes must not evict installed app identity or cancel its load. */
    fun invalidateMedia() {
        bindings.filterValues { it.key.source !is InstalledIcon }.keys.toList().forEach(::clear)
        cache.snapshot().keys.filter { it.source !is InstalledIcon }.forEach { cache.remove(it) }
        misses.snapshot().keys.filter { it.source !is InstalledIcon }.forEach { misses.remove(it) }
    }

    fun invalidateRemote() {
        bindings.filterValues { it.key.version != null }.keys.toList().forEach(::clear)
        cache.snapshot().keys.filter { it.version!=null }.forEach { cache.remove(it) }
        misses.snapshot().keys.filter { it.version!=null }.forEach { misses.remove(it) }
    }

    fun bind(view: ImageView, entry: Entry? = null, app: AppUsage? = null, remote: RemoteEntry? = null) {
        clear(view)
        when {
            remote != null -> {
                if(remote.uri.authority==appContext.packageName+".centeral") {
                    val version=remote.thumbnailVersion ?: return
                    if(remote.directory || remote.trashed)return
                    load(view,Key(remote.uri,remote.size,version=version)) { signal ->
                        val png=linkedFolders.bind(remote.uri).thumbnail(
                            DocumentsContract.getDocumentId(remote.uri),version,signal)
                        sampledImage(ImageDecoder.createSource(ByteBuffer.wrap(png)),side)
                    }
                    return
                }
                if (remote.flags and DocumentsContract.Document.FLAG_SUPPORTS_THUMBNAIL == 0) return
                // Generic SAF may supply a reliable modified timestamp.
                // Same-size replacements must not reuse the old cached raster.
                // Unknown metadata keeps its existing cache-key semantics.
                load(view,Key(remote.uri,remote.size,remote.modifiedMillis?.takeIf { it>0 } ?: 0)) { signal ->
                    if (Build.VERSION.SDK_INT >= 29) appContext.contentResolver.loadThumbnail(remote.uri,size,signal)
                    else DocumentsContract.getDocumentThumbnail(appContext.contentResolver,remote.uri,Point(side,side),signal)
                }
            }
            app != null -> load(view,Key(InstalledIcon(app.id,app.iconSource),0)) {
                appContext.packageManager.getApplicationIcon(app.id).toBitmap(side,side)
            }
            entry != null && !entry.directory -> {
                val file = entry.file
                val key = Key(file,entry.size,entry.modified)
                val type = Preview.mime(file)
                when {
                    type.startsWith("audio/") -> load(view,key) { audioCover(file,side,it) }
                    type.startsWith("image/") || type == "application/octet-stream" && file.extension.isEmpty() ->
                        load(view,key) { sampledImage(ImageDecoder.createSource(file),side) }
                    type.startsWith("video/") -> load(view,key) { video(file,it) }
                    type == "application/pdf" -> load(view,key) { pdf(file) }
                    file.extension.equals("apk",true) -> load(view,key) { apk(file) }
                    file.extension.lowercase() in office -> load(view,key) { embedded(file) }
                    type.startsWith("text/") || type in textTypes -> load(view,key) { text(file) }
                }
            }
        }
    }

    private fun load(view: ImageView, key: Key, decode: (CancellationSignal) -> Bitmap?) {
        cache.get(key)?.let { view.setImageBitmap(it); return }
        if ((misses.get(key) ?: 0L) > SystemClock.elapsedRealtime()) return
        if (!scope.isActive) return
        val request = pending[key] ?: Request(key)
        request.views.add(view)
        bindings[view] = request
        if (pending.put(key,request) != null) return
        request.job = scope.launch {
            val bitmap = try {
                withContext(if (key.version != null) linkedWorker else workers) {
                    request.started = true
                    ensureActive()
                    if (key.source is File && !key.source.isFile) null else decode(request.signal)
                }
            } catch (e: Exception) {
                if (e !is CancellationException && e !is android.os.OperationCanceledException) null
                else {
                    // The producer may retire while multiple rows are still bound.
                    // A late cancellation must not evict a replacement request.
                    if (pending.remove(key,request)) {
                        for (target in request.views) bindings.remove(target,request)
                    }
                    if (e is CancellationException) throw e
                    return@launch
                }
            }
            if (pending[key] !== request) return@launch
            pending.remove(key)
            if (bitmap != null) cache.put(key,bitmap) else misses.put(key,SystemClock.elapsedRealtime()+30000L)
            for (target in request.views) {
                bindings.remove(target)
                if (bitmap != null) target.setImageBitmap(bitmap)
            }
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

    private val textTypes = setOf("application/json","application/xml","application/javascript","application/yaml")
    private val office = setOf("docx","xlsx","pptx","docm","xlsm","pptm","ppsx","odt","ods","odp","odg",
        "ott","ots","otp","ora","kra","epub","cbz","xapk","apkm","3mf")
    private val previews = listOf("Thumbnails/thumbnail.png","docProps/thumbnail.jpeg","docProps/thumbnail.jpg",
        "docProps/thumbnail.png","Metadata/thumbnail.png","preview.png","icon.png","cover.jpg","cover.png")
    private fun embedded(file: File): Bitmap? = ZipFile(file).use { zip ->
        val item = previews.firstNotNullOfOrNull { zip.getEntry(it) }
            ?: if (file.extension.equals("cbz",true) || file.extension.equals("epub",true)) {
                zip.entries().asSequence().take(512).firstOrNull {
                    val name = it.name.substringAfterLast('/').lowercase()
                    (file.extension.equals("cbz",true) || "cover" in name) &&
                        (name.endsWith(".jpg") || name.endsWith(".jpeg") || name.endsWith(".png") || name.endsWith(".webp"))
                }
            } else null
        if (item == null || item.size !in 1L..4194304L) return null
        val bytes = ByteArray(item.size.toInt())
        DataInputStream(zip.getInputStream(item)).use { it.readFully(bytes) }
        sampledImage(ImageDecoder.createSource(ByteBuffer.wrap(bytes)),side)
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

private fun sampledImage(source: ImageDecoder.Source, side: Int) = ImageDecoder.decodeBitmap(source) { decoder, info, _ ->
    val largest = maxOf(info.size.width,info.size.height)
    if (largest > side) {
        val scale = side.toFloat() / largest
        decoder.setTargetSize((info.size.width*scale).roundToInt().coerceAtLeast(1),
            (info.size.height*scale).roundToInt().coerceAtLeast(1))
    }
}

internal fun audioCover(file: File, side: Int, signal: CancellationSignal? = null): Bitmap? {
    signal?.throwIfCanceled()
    val bytes = try {
        val reader = MediaMetadataRetriever()
        try {
            file.inputStream().use { reader.setDataSource(it.fd) }
            reader.embeddedPicture
        } finally { reader.release() }
    } catch (_: Exception) { null }
    signal?.throwIfCanceled()
    if (bytes != null && bytes.size in 1..8388608) {
        try { return sampledImage(ImageDecoder.createSource(ByteBuffer.wrap(bytes)),side) }
        catch (_: Exception) { /* Try the album directory if the tag is damaged. */ }
    }
    val parent = file.parentFile ?: return null
    for (name in listOf("cover.jpg","folder.jpg","cover.png","folder.png","Cover.jpg","Folder.jpg","cover.webp")) {
        signal?.throwIfCanceled()
        val art = File(parent,name)
        if (art.isFile) try { return sampledImage(ImageDecoder.createSource(art),side) }
        catch (_: Exception) { continue }
    }
    return null
}
