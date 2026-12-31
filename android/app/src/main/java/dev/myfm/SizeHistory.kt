package dev.myfm

import java.util.concurrent.atomic.AtomicBoolean

// Only sizes are retained. Names and regular file sizes come from live listings.
internal class SizeHistory(private val limit: Int = 32768) {
    private data class Measure(val key: String?, val modified: Long, val bytes: Long, val partial: Boolean)
    data class Snapshot(val sizes: Map<String,Long>, val partial: Set<String>)
    private val folders = LinkedHashMap<String,Map<String,Measure>>(16,.75f,true)
    private var count = 0

    @Synchronized fun read(path: String, entries: List<Entry>): Snapshot? {
        val saved = folders[path] ?: return null
        val sizes = HashMap<String,Long>()
        val partial = mutableSetOf<String>()
        for (entry in entries) {
            if (!entry.directory) continue
            val name = entry.file.name
            val measure = saved[name] ?: continue
            if (measure.modified != entry.modified || measure.key != entry.localReceipt?.key) continue
            sizes[name] = measure.bytes
            if (measure.partial) partial += name
        }
        return Snapshot(sizes,partial)
    }

    fun save(path: String, entries: List<Entry>, sizes: Map<String,Long>, partial: Set<String>, cancelled: AtomicBoolean) {
        val rows = mutableMapOf<String,Measure>()
        for (entry in entries) {
            if (!entry.directory) continue
            val name = entry.file.name
            val bytes = sizes[name] ?: continue
            rows[name] = Measure(entry.localReceipt?.key,entry.modified,bytes,name in partial)
            if (rows.size > limit) break
        }
        synchronized(this) {
            if (cancelled.get()) return
            count -= folders.remove(path)?.size ?: 0
            // An oversized refresh still supersedes this path's old totals.
            if (rows.isEmpty() || rows.size > limit) return
            folders[path] = rows
            count += rows.size
            while (folders.size > 64 || count > limit)
                count -= folders.remove(folders.keys.first())!!.size
        }
    }
}
