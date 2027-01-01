package app.smallthingz.trash

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.os.Environment
import android.os.storage.StorageManager
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.*
import java.nio.file.attribute.BasicFileAttributes
import java.util.UUID
import java.util.concurrent.TimeUnit

data class TrashItem(val id: String, val file: File, val originalName: String, val trashedAt: Long,
                     val original: File, val volume: File, val relative: String = "",
                     val receipt: TrashReceipt? = null, val rootOriginal: File = original)

/** Route labels carry no mutation authority. Each fresh list obtains exact receipts. */
data class TrashPath(val volume: File, val id: String, val relative: String = "", val rootName: String = "Trash folder") {
    fun encode() = org.json.JSONArray().put(volume.path).put(id).put(relative).put(rootName)
    companion object {
        fun decode(json: org.json.JSONArray?): TrashPath? = json?.let {
            runCatching { require(it.length()==4); TrashPath(File(it.getString(0)),it.getString(1),it.getString(2),it.getString(3)) }.getOrNull()
        }
    }
    fun parent() = if (relative.isEmpty()) null else copy(relative=relative.substringBeforeLast('/',""))
}
data class TrashReceipt(val root: String, val info: String, val infoText: String, val leaf: String)

internal object TrashNative {
    init { System.loadLibrary("myfm_android") }
    @JvmStatic external fun stamp(path: String): String
    @JvmStatic external fun operate(kind: String, source: String, payload: String, meta: String, target: String,
        rootStamp: String, infoStamp: String, infoText: String, leafStamp: String): String
}


object SharedTrash {
    private const val BIN = ".MyFM-Trash"
    private const val JOB = 0x4d464d
    private val retention = TimeUnit.DAYS.toMillis(30)

    private fun roots(context: Context): List<File> {
        val storage = context.getSystemService(StorageManager::class.java)
        return if (android.os.Build.VERSION.SDK_INT >= 30)
            storage.storageVolumes.filter { it.state == Environment.MEDIA_MOUNTED }.mapNotNull { it.directory }
        else listOf(Environment.getExternalStorageDirectory())
    }

    private fun location(root: File, relative: String): File {
        val parts = relative.split('/')
        require(parts.none { it.isBlank() || it == "." || it == ".." || it.equals(BIN, true) } &&
            !relative.contains('\\') && relative.none { it.isISOControl() })
        val path = root.resolve(relative)
        require(path.absoluteFile == path.canonicalFile && path.toPath().startsWith(root.toPath()))
        return path
    }

    fun trash(context: Context, file: File): String {
        val root = roots(context).singleOrNull { file.toPath().startsWith(it.toPath()) }
            ?: error("Not on mounted shared storage")
        val result = put(root, file)
        runCatching { schedule(context) }
        return result
    }

    internal fun put(root: File, file: File, now: Long = System.currentTimeMillis()): String {
        val relative = file.relativeTo(root).invariantSeparatorsPath
        require(location(root, relative) == file && (file.isDirectory || file.isFile))
        val bin = root.resolve(BIN)
        require(bin.canonicalFile == bin && (bin.mkdir() || bin.isDirectory))
        val id = UUID.randomUUID().toString()
        val record = bin.resolve(id)
        check(record.mkdir())
        val meta = record.resolve("info.json")
        val data = record.resolve("data")
        try {
            check(data.mkdir())
            val info = JSONObject().put("path", relative).put("time", now).toString().toByteArray()
            Files.write(meta.toPath(), info, StandardOpenOption.CREATE_NEW)
            Files.move(file.toPath(), data.resolve(file.name).toPath())
            return id
        } catch (e: Exception) {
            if (data.delete() || !data.exists()) { meta.delete(); record.delete() }
            throw e
        }
    }

    internal fun items(root: File): List<TrashItem> {
        val bin = root.resolve(BIN)
        if (bin.canonicalFile != bin) return emptyList()
        return bin.listFiles().orEmpty().mapNotNull { record ->
            runCatching {
                require(UUID.fromString(record.name).toString() == record.name && record.canonicalFile == record)
                val meta = record.resolve("info.json")
                require(meta.canonicalFile == meta && meta.isFile && meta.length() in 1..16384)
                val raw = meta.readText()
                val info = JSONObject(raw)
                val original = location(root, info.getString("path"))
                val file = record.resolve("data").resolve(original.name)
                require(file.canonicalFile == file && (file.isDirectory || file.isFile))
                TrashItem(record.name, file, original.name, info.getLong("time"), original, root)
            }.getOrNull()
        }
    }

    fun list(context: Context) = roots(context).flatMap { runCatching { items(it) }.getOrDefault(emptyList()) }
        .sortedByDescending { it.trashedAt }

    private fun rootRecord(item: TrashItem): File = item.volume.resolve(BIN).resolve(item.id)
    private fun payload(item: TrashItem): File = rootRecord(item).resolve("data").resolve(item.rootOriginal.name)
    private fun capture(item: TrashItem): TrashItem {
        val source = payload(item)
        val meta = rootRecord(item).resolve("info.json")
        val info = TrashNative.stamp(meta.path)
        val text = meta.readText()
        val original = location(item.volume,JSONObject(text).getString("path"))
        require(original == item.rootOriginal && (if(item.relative.isEmpty()) original else location(original,item.relative)) == item.original) { "Trash metadata changed" }
        val stamp = TrashNative.stamp(source.path).substringBefore('|')
        val leaf = TrashNative.stamp(item.file.path)
        check(info == TrashNative.stamp(meta.path)) { "Trash metadata changed" }
        return item.copy(receipt=TrashReceipt(stamp,info,text,leaf))
    }
    internal fun displayed(root: File): List<TrashItem> = items(root).map { runCatching { capture(it) }.getOrDefault(it) }
    fun displayed(context: Context) = roots(context).flatMap { displayed(it) }.sortedByDescending { it.trashedAt }
    internal fun children(root: File, path: TrashPath): List<TrashItem> {
        require(root == path.volume)
        val item = items(root).singleOrNull { it.id == path.id } ?: error("Trash folder unavailable")
        val folder = if (path.relative.isEmpty()) item.file else location(item.file,path.relative)
        require(folder.canonicalFile == folder && folder.isDirectory) { "Trash folder unavailable" }
        val children = folder.listFiles() ?: error("Cannot read Trash folder")
        class Child(val row: TrashItem, val directory: Boolean) {
            val key = row.originalName.lowercase()
        }
        val entries = children.mapNotNull { child -> runCatching {
            val relative = child.relativeTo(item.file).invariantSeparatorsPath
            require(location(item.file,relative) == child)
            val directory = child.isDirectory
            require(directory || child.isFile)
            val row = item.copy(file=child,originalName=child.name,original=location(item.original,relative),relative=relative)
            Child(runCatching { capture(row) }.getOrDefault(row), directory)
        }.getOrNull() }
        return entries.sortedWith(compareByDescending<Child> { it.directory }.thenBy { it.key }).map { it.row }
    }
    fun children(context: Context, path: TrashPath): List<TrashItem> {
        val root = roots(context).singleOrNull { it == path.volume } ?: error("Trash storage unavailable")
        return children(root,path)
    }
    private fun checked(item: TrashItem): TrashReceipt {
        val expected = requireNotNull(item.receipt) { "Refresh Trash" }
        check(capture(item).receipt == expected) { "Trash item changed; refresh" }
        return expected
    }
    fun readable(item: TrashItem): File { checked(item); return item.file }
    fun restoreChecked(item: TrashItem): File {
        val r = checked(item)
        TrashNative.operate("restore",item.file.path,payload(item).path,rootRecord(item).resolve("info.json").path,item.original.path,r.root,r.info,r.infoText,r.leaf)
        return item.original
    }
    fun moveChecked(item: TrashItem, target: File): File {
        val r = checked(item)
        val dest = target.resolve(item.originalName)
        TrashNative.operate("move",item.file.path,payload(item).path,rootRecord(item).resolve("info.json").path,dest.path,r.root,r.info,r.infoText,r.leaf)
        return dest
    }
    fun deleteChecked(item: TrashItem) {
        val r = checked(item)
        TrashNative.operate("delete",item.file.path,payload(item).path,rootRecord(item).resolve("info.json").path,"",r.root,r.info,r.infoText,r.leaf)
    }
    /** Snapshot before confirmation; never re-enumerate newly arrived items for deletion. */
    fun emptyChecked(snapshot: List<TrashItem>) {
        require(snapshot.all { it.relative.isEmpty() } && snapshot.map { it.volume to it.id }.distinct().size==snapshot.size)
        snapshot.forEach(::checked)
        var done = 0
        try { snapshot.forEach { deleteChecked(it); done++ } } catch (e: Exception) { throw IOException("Deleted $done of ${snapshot.size}: ${e.message}",e) }
    }

    private fun cleanup(item: TrashItem) {
        val data = requireNotNull(item.file.parentFile)
        val record = requireNotNull(data.parentFile)
        data.delete()
        record.resolve("info.json").delete()
        record.delete()
    }

    fun restore(context: Context, id: String): File = restore(list(context).single { it.id == id })
    internal fun restore(item: TrashItem): File {
        val parent = requireNotNull(item.original.parentFile)
        require(parent.canonicalFile == parent && parent.isDirectory) { "Original folder unavailable" }
        Files.move(item.file.toPath(), item.original.toPath())
        cleanup(item)
        return item.original
    }

    fun delete(context: Context, id: String) = delete(list(context).single { it.id == id })
    internal fun delete(item: TrashItem) {
        require(item.file.canonicalFile == item.file)
        Files.walkFileTree(item.file.toPath(), object : SimpleFileVisitor<Path>() {
            override fun visitFile(path: Path, attrs: BasicFileAttributes): FileVisitResult {
                Files.delete(path)
                return FileVisitResult.CONTINUE
            }
            override fun postVisitDirectory(path: Path, error: IOException?): FileVisitResult {
                if (error != null) throw error
                Files.delete(path)
                return FileVisitResult.CONTINUE
            }
        })
        cleanup(item)
    }

    internal fun expired(item: TrashItem, now: Long) = item.trashedAt in 1..(now - retention)
    fun schedule(context: Context) {
        val jobs = context.getSystemService(JobScheduler::class.java)
        if (jobs.getPendingJob(JOB) == null)
            jobs.schedule(JobInfo.Builder(JOB, ComponentName(context, TrashExpiry::class.java))
                .setPersisted(true).setPeriodic(TimeUnit.DAYS.toMillis(1)).build())
    }
}

class TrashExpiry : JobService() {
    @Volatile private var worker: Thread? = null
    override fun onStartJob(params: JobParameters): Boolean {
        val task = Thread {
            try {
                val now = System.currentTimeMillis()
                for (item in SharedTrash.list(this)) {
                    if (Thread.interrupted()) break
                    if (SharedTrash.expired(item, now)) runCatching { SharedTrash.delete(item) }
                }
            } finally { if (worker === Thread.currentThread()) jobFinished(params, false) }
        }
        worker = task
        task.start()
        return true
    }
    override fun onStopJob(params: JobParameters): Boolean {
        worker?.interrupt()
        worker = null
        return true
    }
}
