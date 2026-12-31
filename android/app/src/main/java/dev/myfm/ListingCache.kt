package dev.myfm

import android.os.CancellationSignal
import kotlinx.coroutines.*

/** Completed pages are bounded LRU entries; active reads belong to their
 * current waiters, never to an evictable cache slot or retired navigation. */
internal class ListingCache<K,V>(private val scope: CoroutineScope, private val now: () -> Long) {
    private class Lease<V>(val rows: List<V>, val generation: Any)
    private class Page<V>(val rows: List<V>, val time: Long)
    private class Read<V>(val generation: Any) {
        val signal = CancellationSignal()
        val result = CompletableDeferred<List<V>>()
        var waiters = 0
    }
    private val pages = LinkedHashMap<K,Page<V>>(16,.75f,true)
    private val active = HashMap<K,Read<V>>()
    private var generation = Any()

    fun clear() {
        val retired = synchronized(this) {
            generation = Any()
            pages.clear()
            active.values.toList().also { active.clear() }
        }
        retired.forEach(::retire)
    }

    @Synchronized fun peek(key: K): List<V>? =
        pages[key]?.takeIf { now()-it.time < 30_000 }?.rows

    suspend fun get(key: K, read: (CancellationSignal) -> List<V>): List<V> = readLease(key,read).rows

    /** Presentation may suspend on another dispatcher. A clear during that
     * work must retire it as well as the original transport continuation. */
    suspend fun <R> getMapped(key: K, read: (CancellationSignal) -> List<V>,
                              map: suspend (List<V>) -> R): R {
        val lease=readLease(key,read)
        val mapped=try { map(lease.rows) }
            catch(failure:Exception) { checkGeneration(lease.generation);throw failure }
        currentCoroutineContext().ensureActive()
        checkGeneration(lease.generation)
        return mapped
    }

    private fun checkGeneration(token:Any) {
        if (!synchronized(this) { generation === token })
            throw CancellationException("Listing generation retired")
    }

    private suspend fun readLease(key: K, read: (CancellationSignal) -> List<V>): Lease<V> {
        currentCoroutineContext().ensureActive()
        var start = false
        val original = synchronized(this) {
            pages[key]?.takeIf { now()-it.time < 2_000 }?.let { return Lease(it.rows,generation) }
            pages.remove(key)
            (active[key] ?: Read<V>(generation).also { active[key]=it; start=true }).also { ++it.waiters }
        }
        try {
            if (start) {
                val producer = scope.launch(Dispatchers.IO) {
                    try {
                        // A clear/last waiter may retire this lazy worker before it starts.
                        if (!synchronized(this@ListingCache) { active[key] === original }) return@launch
                        original.signal.throwIfCanceled()
                        val rows = read(original.signal)
                        original.signal.throwIfCanceled()
                        val publish = synchronized(this@ListingCache) {
                            if (active[key] !== original) false
                            else {
                                active.remove(key)
                                if (rows.size <= 1024) {
                                    pages[key] = Page(rows,now())
                                    if (pages.size > 16) pages.remove(pages.keys.first())
                                }
                                true
                            }
                        }
                        // Completing a Deferred may resume an unconfined waiter
                        // immediately. No callback runs inside the cache monitor.
                        if (publish) original.result.complete(rows)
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
            val rows = try { original.result.await() }
                catch (failure: Exception) { checkGeneration(original.generation);throw failure }
            currentCoroutineContext().ensureActive()
            // A clear can occur after publication but before this continuation
            // runs. The old result/exception must not reach the new navigation.
            checkGeneration(original.generation)
            return Lease(rows,original.generation)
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
        original.signal.cancelProvider()
    }
}
