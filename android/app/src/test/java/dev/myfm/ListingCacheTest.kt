package dev.myfm

import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CountDownLatch
import kotlin.concurrent.thread

class ListingCacheTest {
    private var time = 0L
    private val cache = ListingCache<String,Int> { time }

    @Test fun warmBackAndRefresh() {
        var calls = 0
        fun open() = cache.get("a") { listOf(++calls) }
        assertEquals(open(),open())
        assertEquals(1,calls)
        time = 2100
        assertEquals(listOf(1),cache.peek("a"))
        assertEquals(listOf(2),open())
        assertNull(cache.peek("other"))
        time += 30000
        assertNull(cache.peek("a"))
        cache.clear()
        assertEquals(listOf(3),open())
    }

    @Test fun invalidateDuringRead() {
        val start = CountDownLatch(1)
        val finish = CountDownLatch(1)
        val t = thread { cache.get("a") { start.countDown(); finish.await(); listOf(1) } }
        start.await()
        cache.clear()
        cache.get("a") { listOf(2) }
        finish.countDown()
        t.join()
        assertEquals(listOf(2),cache.peek("a"))
    }

    @Test fun retryAfterFailure() {
        assertTrue(runCatching { cache.get("a") { error("offline") } }.isFailure)
        assertEquals(listOf(1),cache.get("a") { listOf(1) })
    }
}
