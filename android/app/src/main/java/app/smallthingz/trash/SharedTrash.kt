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
                     val original: File, val volume: File)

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
                val info = JSONObject(meta.readText())
                val original = location(root, info.getString("path"))
                val file = record.resolve("data").resolve(original.name)
                require(file.canonicalFile == file && (file.isDirectory || file.isFile))
                TrashItem(record.name, file, original.name, info.getLong("time"), original, root)
            }.getOrNull()
        }
    }

    fun list(context: Context) = roots(context).flatMap { runCatching { items(it) }.getOrDefault(emptyList()) }
        .sortedByDescending { it.trashedAt }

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
