package dev.myfm

import java.io.File
import java.nio.file.Files
import kotlinx.coroutines.CancellationException

/** A bounded observation of direct children only. Unknown is never represented by 0. */
internal data class DirectFolderCount(val observed: Int, val complete: Boolean) {
    fun label(): String = (if (complete) "" else "≥ ") + observed + if (observed == 1) " item" else " items"
}

internal object DirectFolderCounts {
    fun count(file: File, expected: LocalFileReceipt, cancelled: ()->Boolean,
              maxEntries: Int = 4096, budgetNanos: Long = 150_000_000L,
              now: ()->Long = System::nanoTime): DirectFolderCount? {
        require(maxEntries > 0 && budgetNanos > 0)
        fun live() { if (cancelled()) throw CancellationException("Folder count retired") }
        fun exact() = expected.directory && file.absoluteFile == file.canonicalFile && LocalFileReceipt.read(file)==expected
        return try {
            live(); if (!exact()) return null
            val start=now()
            var observed=0
            var visited=0
            var complete=true
            Files.newDirectoryStream(file.toPath()).use { stream ->
                val iterator=stream.iterator()
                while(true) {
                    live()
                    if(!iterator.hasNext())break
                    live()
                    if(visited >= maxEntries || now()-start >= budgetNanos) { complete=false;break }
                    val entry=iterator.next()
                    visited++
                    if(!entry.fileName.toString().equals(".MyFM-Trash",true)) observed++
                }
            }
            live(); if(!exact() || !complete && observed==0) null else DirectFolderCount(observed,complete)
        } catch(e:CancellationException) { throw e }
        catch(_:Exception) { null }
    }
}
