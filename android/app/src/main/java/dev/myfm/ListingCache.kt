package dev.myfm

import android.os.CancellationSignal
import kotlinx.coroutines.*

/** Completed pages are bounded LRU entries; active reads belong to their
 * current waiters, never to an evictable cache slot or retired navigation. */
internal class ListingCache<K,V>(private val scope: CoroutineScope, private val now: () -> Long) {
    private class Page<V>(val rows: List<V>, val time: Long)
    private class Read<V> {
        val signal = CancellationSignal()
        val result = CompletableDeferred<List<V>>()
        var waiters = 0
    }
    private val pages = LinkedHashMap<K,Page<V>>(16,.75f,true)
    private val active = HashMap<K,Read<V>>()

    fun clear() {
        val retired = synchronized(this) {
            pages.clear()
            active.values.toList().also { active.clear() }
        }
        retired.forEach(::retire)
    }

    @Synchronized fun peek(key: K): List<V>? =
        pages[key]?.takeIf { now()-it.time < 30_000 }?.rows

    suspend fun get(key: K, read: (CancellationSignal) -> List<V>): List<V> {
        currentCoroutineContext().ensureActive()
        var start = false
        val original = synchronized(this) {
            pages[key]?.takeIf { now()-it.time < 2_000 }?.let { return it.rows }
            pages.remove(key)
            (active[key] ?: Read<V>().also { active[key]=it; start=true }).also { ++it.waiters }
        }
        try {
            if (start) {
                val producer = scope.launch(Dispatchers.IO) {
                    try {
                        original.signal.throwIfCanceled()
                        val rows = read(original.signal)
                        original.signal.throwIfCanceled()
                        synchronized(this@ListingCache) {
                            if (active[key] === original) {
                                active.remove(key)
                                if (rows.size <= 1024) {
                                    pages[key] = Page(rows,now())
                                    if (pages.size > 16) pages.remove(pages.keys.first())
                                }
                                original.result.complete(rows)
                            }
                        }
                    } catch (failure: Exception) {
                        synchronized(this@ListingCache) {
                            if (active[key] === original) active.remove(key)
                        }
                        original.result.completeExceptionally(failure)
                    }
                }
                // Also handles cancellation before the producer starts.
                producer.invokeOnCompletion { failure ->
                    if (failure != null) {
                        synchronized(this) {
                            if (active[key] === original) active.remove(key)
                        }
                        original.result.completeExceptionally(failure)
                    }
                }
            }
            return original.result.await()
        } finally {
            val last = synchronized(this) {
                --original.waiters
                if (original.waiters == 0 && active[key] === original) {
                    active.remove(key)
                    true
                } else false
            }
            if (last) retire(original)
        }
    }

    private fun retire(original: Read<V>) {
        original.result.cancel()
        original.signal.cancel()
    }
}
