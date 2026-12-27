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
    init {
        require(mode in setOf("r", "rw", "wt", "w", "wa", "rwt"))
        require(mode == "r" || writable)
    }

    fun prepare() {
        if (mode == "wt" || mode == "w" || mode == "rwt") {
            check(folders.change("truncate", id) { put("size", 0) }.getBoolean("ok"))
            size = 0
            dirty = true
        }
        require(size >= 0)
    }

    override fun onGetSize() = size
    override fun onRead(offset: Long, count: Int, data: ByteArray): Int = try {
        require(mode.startsWith("r") && offset >= 0 && count >= 0)
        val length = minOf((size - offset).coerceAtLeast(0), BLOCK.toLong(), count.toLong()).toInt()
        if (length > 0) {
            val bytes = folders.read(id, offset, length, null)
            check(bytes.size == length)
            bytes.copyInto(data)
        }
        length
    } catch (_: Exception) { throw ErrnoException("read", EIO) }

    override fun onWrite(offset: Long, count: Int, data: ByteArray): Int = try {
        require(mode != "r" && offset >= 0)
        val pos = if (mode == "wa") size else offset
        val length = count.coerceAtMost(BLOCK)
        require(length in 1..data.size && pos <= Long.MAX_VALUE - length)
        val written = folders.change("write", id) {
            put("offset", pos)
            put("hex", data.toHexString(0, length))
        }.getInt("written")
        check(written in 1..length)
        size = maxOf(size, pos + written)
        dirty = true
        written
    } catch (_: Exception) { throw ErrnoException("write", EIO) }

    override fun onFsync() {} // The peer acknowledges each write before onWrite returns.
    override fun onRelease() { if (dirty) changed() }
}
