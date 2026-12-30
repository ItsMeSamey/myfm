package dev.myfm

import android.app.Activity
import android.content.ComponentName
import android.content.ServiceConnection
import android.content.pm.PackageManager.PERMISSION_GRANTED
import android.os.*
import android.system.Os
import android.system.OsConstants.*
import android.widget.Toast
import rikka.shizuku.Shizuku
import java.io.*
import java.util.UUID
import kotlin.concurrent.thread
import kotlin.system.exitProcess

enum class Mode { Local, Shizuku, Root }
data class Entry(val file: File, val directory: Boolean, val size: Long, val modified: Long,
                 val reader: Mode = Mode.Local, val document: android.net.Uri? = null, val localReceipt: LocalFileReceipt? = null,
                 val directItems: Int? = null)

private const val LIST = 1
private const val READ = 2
private const val LIMIT = 256L * 1024 * 1024
private const val REQUEST = 763

private fun children(dir: File) = dir.listFiles() ?: throw IOException("Cannot list $dir")
data class LocalFileReceipt(val key: String, val directory: Boolean, val size: Long, val modified: java.nio.file.attribute.FileTime) {
    companion object {
        fun read(file: File): LocalFileReceipt? = runCatching {
            val a = java.nio.file.Files.readAttributes(file.toPath(),java.nio.file.attribute.BasicFileAttributes::class.java,java.nio.file.LinkOption.NOFOLLOW_LINKS)
            if ((a.isDirectory || a.isRegularFile) && a.fileKey()!=null) LocalFileReceipt(a.fileKey().toString(),a.isDirectory,a.size(),a.lastModifiedTime()) else null
        }.getOrNull()
    }
}
private fun entry(f: File): Entry {
    val receipt = LocalFileReceipt.read(f)
    return if (receipt != null) Entry(f,receipt.directory,receipt.size,receipt.modified.toMillis(),localReceipt=receipt)
        else Entry(f,f.isDirectory,f.length(),f.lastModified())
}

// Both elevated processes implement the same two read-only operations.
class FileService : Binder() {
    companion object {
        @JvmStatic fun main(args: Array<String>) {
            try {
                check(Os.getuid() == 0)
                val input = DataInputStream(System.`in`)
                serve(input.readInt(), File(input.readUTF()), FileOutputStream(FileDescriptor.out))
                exitProcess(0)
            } catch (_: Exception) {
                exitProcess(1)
            }
        }

        private fun serve(op: Int, file: File, stream: OutputStream) {
            val out = DataOutputStream(stream.buffered())
            require(file.isAbsolute)
            when (op) {
                LIST -> {
                    for (child in children(file)) {
                        val e = entry(child)
                        out.writeUTF(child.name)
                        out.writeBoolean(e.directory)
                        out.writeLong(e.size)
                        out.writeLong(e.modified)
                    }
                    out.writeUTF("")
                }
                READ -> {
                    val fd = Os.open(file.path, O_RDONLY or O_NONBLOCK or O_CLOEXEC, 0)
                    try {
                        val stat = Os.fstat(fd)
                        require(S_ISREG(stat.st_mode)) { "Only regular files can be exported" }
                        out.writeLong(stat.st_size)
                        if (stat.st_size in 0..LIMIT) {
                            val buffer = ByteArray(65536)
                            var remaining = stat.st_size
                            while (remaining > 0) {
                                val n = Os.read(fd, buffer, 0, minOf(remaining, buffer.size.toLong()).toInt())
                                if (n <= 0) throw EOFException("File changed during export")
                                out.write(buffer, 0, n)
                                remaining -= n
                            }
                        }
                    } finally {
                        Os.close(fd)
                    }
                }
                else -> error("Unknown operation")
            }
            out.flush()
        }
    }

    override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
        if (code == 16777115) exitProcess(0) // Shizuku destroy
        if (code != LIST && code != READ) return super.onTransact(code, data, reply, flags)
        val pipe = data.readTypedObject(ParcelFileDescriptor.CREATOR)!!
        try {
            serve(code, File(data.readString()!!), ParcelFileDescriptor.AutoCloseOutputStream(pipe))
            pipe.close()
        } catch (e: Exception) {
            pipe.closeWithError(e.message ?: "Read failed")
        }
        return true
    }
}

class Access(private val activity: Activity, private val lostShizuku: () -> Unit) {
    private val args = Shizuku.UserServiceArgs(ComponentName(activity, FileService::class.java))
        .processNameSuffix("files").daemon(false)
    @Volatile private var service: IBinder? = null
    private var pending: ((Boolean) -> Unit)? = null
    private var requestId = 0
    private var bound = false
    private var closed = false
    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, binder: IBinder) {
            if (closed || !bound) return
            service = binder
            finishRequest()
        }
        override fun onServiceDisconnected(name: ComponentName) {
            service = null
            if (!closed && bound) {
                bound = false
                fail("Shizuku disconnected")
                lostShizuku()
            }
        }
    }
    private val listener = Shizuku.OnRequestPermissionResultListener { code, grant ->
        if (code == REQUEST && pending != null) {
            if (grant == PERMISSION_GRANTED) bind() else fail("Shizuku access denied")
        }
    }

    init { Shizuku.addRequestPermissionResultListener(listener) }

    private fun finishRequest() {
        val ready = pending
        pending = null
        ready?.invoke(true)
    }

    private fun fail(message: String) {
        val callback = pending
        pending = null
        callback?.invoke(false)
        Toast.makeText(activity, message, Toast.LENGTH_LONG).show()
    }

    private fun bind() {
        try {
            bound = true
            Shizuku.bindUserService(args, connection)
        } catch (e: Exception) {
            bound = false
            fail(e.message ?: "Cannot connect to Shizuku")
        }
    }

    fun request(mode: Mode, ready: (Boolean) -> Unit) {
        pending = null
        val id = ++requestId
        if (mode == Mode.Local) return ready(true)
        if (mode == Mode.Root) {
            thread(name = "root-request") {
                val granted = runCatching {
                    val su = ProcessBuilder("su", "-c", "/system/bin/id -u").start()
                    try {
                        su.outputStream.close()
                        su.inputStream.bufferedReader().use { it.readLine() == "0" } && su.waitFor() == 0
                    } finally {
                        su.destroy()
                    }
                }.getOrDefault(false)
                activity.runOnUiThread {
                    if (!closed && id == requestId) {
                        ready(granted)
                        if (!granted) fail("Root access unavailable or denied")
                    }
                }
            }
            return
        }
        try {
            pending = ready
            when {
                !Shizuku.pingBinder() -> fail("Start Shizuku first")
                Shizuku.checkSelfPermission() != PERMISSION_GRANTED -> Shizuku.requestPermission(REQUEST)
                service?.isBinderAlive == true -> finishRequest()
                else -> bind()
            }
        } catch (e: Exception) {
            fail(e.message ?: "Shizuku unavailable")
        }
    }

    fun disconnect(mode: Mode) {
        if (mode != Mode.Shizuku) return
        val unbind = bound
        bound = false
        service = null
        if (unbind) runCatching { Shizuku.unbindUserService(args, connection, true) }
    }

    fun close() {
        closed = true
        pending = null
        Shizuku.removeRequestPermissionResultListener(listener)
        disconnect(Mode.Shizuku)
    }

    private fun shizuku(op: Int, file: File): InputStream {
        val binder = service ?: error("Reconnect to Shizuku")
        val (read, write) = ParcelFileDescriptor.createReliablePipe()
        val data = Parcel.obtain()
        try {
            data.writeTypedObject(write, Parcelable.PARCELABLE_WRITE_RETURN_VALUE)
            data.writeString(file.absolutePath)
            check(binder.transact(op, data, null, IBinder.FLAG_ONEWAY)) { "Shizuku read failed" }
            return ParcelFileDescriptor.AutoCloseInputStream(read)
        } catch (e: Exception) {
            read.close()
            throw e
        } finally {
            write.close()
            data.recycle()
        }
    }

    private fun <T> remote(mode: Mode, op: Int, file: File, consume: (DataInputStream) -> T): T {
        if (mode == Mode.Shizuku) return DataInputStream(shizuku(op, file).buffered()).use(consume)
        require(mode == Mode.Root)
        // Only the installed APK location goes through the shell. User paths are binary stdin.
        val apk = activity.applicationInfo.sourceDir.replace("'", "'\\''")
        val cmd = "CLASSPATH='$apk' exec /system/bin/app_process / dev.myfm.FileService"
        val process = ProcessBuilder("su", "-c", cmd).redirectError(ProcessBuilder.Redirect.to(File("/dev/null"))).start()
        try {
            DataOutputStream(process.outputStream).use {
                it.writeInt(op)
                it.writeUTF(file.absolutePath)
            }
            val result = DataInputStream(process.inputStream.buffered()).use(consume)
            if (process.waitFor() != 0) throw IOException("Root read failed for $file")
            return result
        } catch (e: EOFException) {
            throw IOException("Root access denied or cannot read $file", e)
        } finally {
            process.destroy()
        }
    }

    /** The protected-folder fallback must distinguish a real permission
     * denial, missing directory and I/O failure; File.listFiles only says null.
     * Same local read authority and Entry mapping, no elevated access. */
    fun listScopedLocal(dir: File): List<Entry> = try {
        java.nio.file.Files.newDirectoryStream(dir.toPath()).use { stream ->
            stream.map { entry(it.toFile()) }
        }
    } catch (failure: java.nio.file.DirectoryIteratorException) {
        throw failure.cause ?: failure
    }

    fun list(dir: File, mode: Mode): List<Entry> {
        if (mode == Mode.Local) return children(dir).map(::entry)
        return remote(mode, LIST, dir) { input ->
            buildList {
                while (true) {
                    val name = input.readUTF()
                    if (name.isEmpty()) break
                    add(Entry(File(dir, name), input.readBoolean(), input.readLong(), input.readLong(), mode))
                }
            }
        }
    }

    @Synchronized fun readable(file: File, mode: Mode): File {
        if (mode == Mode.Local) return file
        require(file.name !in listOf("", ".", ".."))
        val cache = File(activity.cacheDir, "exports").apply { mkdirs() }
        val folder = File(cache, UUID.randomUUID().toString())
        val target = File(folder, file.name)
        try {
            remote(mode, READ, file) { input ->
                val size = input.readLong()
                require(size in 0..LIMIT) { "Export limit is 256 MiB" }
                val old = children(cache).sortedBy { it.lastModified() }
                    .associateWith { it.walk().filter(File::isFile).sumOf(File::length) }
                var used = old.values.sum()
                for ((item, bytes) in old) {
                    if (used + size <= LIMIT) break
                    check(item.deleteRecursively()) { "Cannot clear export cache" }
                    used -= bytes
                }
                check(folder.mkdir()) { "Cannot create export directory" }
                target.outputStream().use { output ->
                    val buffer = ByteArray(65536)
                    var left = size
                    while (left > 0) {
                        val n = minOf(left, buffer.size.toLong()).toInt()
                        input.readFully(buffer, 0, n)
                        output.write(buffer, 0, n)
                        left -= n
                    }
                }
            }
            return target
        } catch (e: Exception) {
            folder.deleteRecursively()
            throw e
        }
    }
}
