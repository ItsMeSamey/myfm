package dev.myfm.centeral

import android.os.ProxyFileDescriptorCallback
import android.system.ErrnoException
import android.system.OsConstants.EIO

internal class RemoteHandle(
    private val folders: Folders,
    private val id: String,
    private var size: Long,
    private val mode: String,
    writable: Boolean,
    private val changed: () -> Unit
) : ProxyFileDescriptorCallback() {
    private var dirty = false
    private var writeRetired: Exception? = null
    private fun requireCurrent(operation:String) {
        writeRetired?.let { throw ErrnoException(operation,EIO,it) }
    }
    init {
        require(mode in setOf("r", "rw", "wt", "w", "wa", "rwt"))
        require(mode == "r" || writable)
    }

    fun prepare() {
        if (mode == "wt" || mode == "w" || mode == "rwt") {
            try {
                check(folders.change("truncate", id) { put("size", 0) }.getBoolean("ok"))
                size = 0
                dirty = true
            } catch(failure:Exception) { writeRetired=failure;dirty=true;throw failure }
        }
        require(size >= 0)
    }

    override fun onGetSize():Long { requireCurrent("size");return size }
    override fun onRead(offset: Long, count: Int, data: ByteArray): Int = try {
        requireCurrent("read")
        require(mode.startsWith("r") && offset >= 0 && count >= 0)
        val length = minOf((size - offset).coerceAtLeast(0), BLOCK.toLong(), count.toLong()).toInt()
        if (length > 0) {
            val bytes = folders.read(id, offset, length, null)
            check(bytes.size == length)
            bytes.copyInto(data)
        }
        length
    } catch (failure: Exception) { throw ErrnoException("read", EIO,failure) }

    override fun onWrite(offset: Long, count: Int, data: ByteArray): Int {
        requireCurrent("write")
        var attempted=false
        try {
            require(mode != "r" && offset >= 0)
            val pos = if (mode == "wa") size else offset
            val length = count.coerceAtMost(BLOCK)
            require(length in 1..data.size && pos <= Long.MAX_VALUE - length)
            attempted=true
            val written = folders.write(id,pos,if(length==data.size)data else data.copyOf(length))
            check(written == length)
            size = maxOf(size, pos + written)
            dirty = true
            return written
        } catch (failure:Exception) {
            // An attempted remote write without exact positive receipt may
            // have applied. Never replay it through the same proxy descriptor
            // (including a VFS-level retry); notify on close for fresh stat.
            if(attempted){writeRetired=failure;dirty=true}
            throw ErrnoException("write",EIO,failure)
        }
    }

    override fun onFsync() { requireCurrent("fsync") } // Writes require positive per-block acknowledgment.

    override fun onRelease() { if (dirty) { dirty=false;changed() } }
}
