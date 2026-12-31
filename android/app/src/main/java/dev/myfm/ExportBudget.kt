package dev.myfm

import java.io.File
import java.io.IOException

internal class ExportBudget(private val limit: Long) {
    // Only this process writes exports. Android may remove files, so
    // recheck the upper bound before evicting anything.
    private var used: Long? = null

    @Synchronized fun write(cache: File, size: Long, copy: () -> Unit) {
        require(size in 0..limit)
        val bytes = used?.takeIf { it <= limit - size } ?: makeRoom(cache, limit - size)
        used = null // A failed copy may leave a partial file.
        copy()
        used = bytes + size
    }

    private fun makeRoom(cache: File, available: Long): Long {
        val files = cache.listFiles() ?: throw IOException("Cannot list $cache")
        val sizes = files.associateWith { it.walk().filter(File::isFile).sumOf(File::length) }
        var bytes = sizes.values.sum()
        if (bytes <= available) return bytes
        for ((file, _) in files.map { it to it.lastModified() }.sortedBy { it.second }) {
            check(file.deleteRecursively()) { "Cannot clear export cache" }
            bytes -= sizes.getValue(file)
            if (bytes <= available) break
        }
        return bytes
    }
}
