package dev.myfm

import java.util.concurrent.ExecutionException
import java.util.concurrent.FutureTask

internal class ListingCache<K,V>(private val now: () -> Long) {
    private class Page<V>(val task: FutureTask<List<V>>, var time: Long? = null)
    private val pages = LinkedHashMap<K, Page<V>>(16, .75f, true)

    @Synchronized fun clear() = pages.clear()

    @Synchronized fun peek(key: K): List<V>? {
        val page = pages[key] ?: return null
        return if (now() - (page.time ?: return null) < 30_000) page.task.get() else null
    }

    fun get(key: K, read: () -> List<V>): List<V> {
        val page = synchronized(this) {
            val old = pages[key]
            if (old != null && old.time?.let { now() - it >= 2_000 } != true) old
            else Page(FutureTask(read)).also {
                pages[key] = it
                if (pages.size > 16) pages.remove(pages.keys.first())
            }
        }
        page.task.run()
        try {
            val rows = page.task.get()
            synchronized(this) {
                if (page.time == null) page.time = now()
                if (rows.size > 1024) pages.remove(key,page)
            }
            return rows
        } catch (e: ExecutionException) {
            synchronized(this) { pages.remove(key,page) }
            throw e.cause ?: e
        }
    }
}
