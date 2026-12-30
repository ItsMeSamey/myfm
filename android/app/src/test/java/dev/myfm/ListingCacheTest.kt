package dev.myfm

import android.os.CancellationSignal
import kotlinx.coroutines.*
import org.junit.After
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35],manifest=Config.NONE)
class ListingCacheTest {
    private var time = 0L
    private val scope=CoroutineScope(SupervisorJob()+Dispatchers.IO)
    private val cache = ListingCache<String,Int>(scope) { time }
    private fun await(latch: CountDownLatch) = assertTrue(latch.await(5,TimeUnit.SECONDS))
    @After fun stop() { cache.clear();scope.cancel() }

    @Test fun warmBackAndRefresh() = runBlocking {
        var calls = 0
        suspend fun open() = cache.get("a") { listOf(++calls) }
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

    @Test fun invalidateDuringRead() = runBlocking {
        val start=CountDownLatch(1);val finish=CountDownLatch(1);val returned=CountDownLatch(1)
        val retired=CountDownLatch(1)
        val old=async(start=CoroutineStart.UNDISPATCHED) {
            cache.get("a") { signal ->
                signal.setOnCancelListener { retired.countDown() }
                start.countDown();await(finish)
                returned.countDown();listOf(1)
            }
        }
        try {
            await(start);cache.clear();await(retired)
            assertEquals(listOf(2),cache.get("a") { listOf(2) })
            finish.countDown();await(returned);old.join()
            assertTrue(old.isCancelled)
            assertEquals(listOf(2),cache.peek("a"))
        } finally { finish.countDown() }
    }

    @Test fun retryAfterFailure() = runBlocking {
        assertTrue(runCatching { cache.get("a") { error("offline") } }.isFailure)
        assertEquals(listOf(1),cache.get("a") { listOf(1) })
    }

    @Test fun survivingSameKeyWaiterDoesNotCancelOriginal() = runBlocking {
        val start=CountDownLatch(1);val finish=CountDownLatch(1)
        val original=AtomicReference<CancellationSignal>()
        val calls=AtomicInteger()
        val first=async(start=CoroutineStart.UNDISPATCHED) {
            cache.get("a") { signal ->
                calls.incrementAndGet();original.set(signal);start.countDown();await(finish);listOf(7)
            }
        }
        try {
            await(start)
            val second=async(start=CoroutineStart.UNDISPATCHED) {
                cache.get("a") { calls.incrementAndGet();error("duplicate read") }
            }
            first.cancelAndJoin()
            assertFalse(original.get().isCanceled)
            assertEquals(1,calls.get())
            finish.countDown()
            assertEquals(listOf(7),second.await())
            assertEquals(listOf(7),cache.peek("a"))
        } finally { finish.countDown() }
    }

    @Test fun lastWaiterCancelsOriginalAndFreshReadDoesNotReplay() = runBlocking {
        val start=CountDownLatch(1);val retired=CountDownLatch(1);val finish=CountDownLatch(1)
        val first=async(start=CoroutineStart.UNDISPATCHED) {
            cache.get("a") { signal ->
                signal.setOnCancelListener { retired.countDown() }
                start.countDown();await(finish);listOf(1)
            }
        }
        try {
            await(start);first.cancelAndJoin();await(retired)
            assertNull(cache.peek("a"))
            assertEquals(listOf(2),cache.get("a") { listOf(2) })
            finish.countDown()
            assertEquals(listOf(2),cache.peek("a"))
        } finally { finish.countDown() }
    }

    @Test fun inFlightReadsNeverEvictedByCompletedPageLru() = runBlocking {
        val start=CountDownLatch(17);val finish=CountDownLatch(1)
        val calls=AtomicInteger()
        val reads=(0 until 17).map { number ->
            async(start=CoroutineStart.UNDISPATCHED) {
                cache.get(number.toString()) { calls.incrementAndGet();start.countDown();await(finish);listOf(number) }
            }
        }
        try {
            await(start)
            val same=async(start=CoroutineStart.UNDISPATCHED) {
                cache.get("0") { calls.incrementAndGet();error("evicted active original") }
            }
            assertEquals(17,calls.get())
            finish.countDown()
            assertEquals(listOf(0),same.await())
            reads.forEachIndexed { n,read -> assertEquals(listOf(n),read.await()) }
            assertEquals(17,calls.get())
            assertEquals(16,(0 until 17).count { cache.peek(it.toString())!=null })
        } finally { finish.countDown() }
    }
}
