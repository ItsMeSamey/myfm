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
import java.util.concurrent.LinkedBlockingQueue
import kotlin.coroutines.CoroutineContext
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

    @Test fun slowProviderCancellationCannotBlockReplacementListing() = runBlocking {
        val caller=Thread.currentThread()
        val cancelThread=AtomicReference<Thread>()
        val start=CountDownLatch(1)
        val cancelling=CountDownLatch(1)
        val release=CountDownLatch(1)
        val first=async(start=CoroutineStart.UNDISPATCHED) {
            cache.get("a") { signal ->
                signal.setOnCancelListener {
                    cancelThread.set(Thread.currentThread())
                    cancelling.countDown()
                    release.await(400,TimeUnit.MILLISECONDS)
                }
                start.countDown()
                await(release)
                listOf(1)
            }
        }
        try {
            await(start)
            val begin=System.nanoTime()
            cache.clear()
            val elapsed=(System.nanoTime()-begin)/1000
            println("Linked cancellation caller ${elapsed}us")
            await(cancelling)
            assertNotSame("clear took ${elapsed}us on caller",caller,cancelThread.get())
            assertEquals(listOf(2),cache.get("a"){listOf(2)})
            first.join()
            assertTrue(first.isCancelled)
        } finally { release.countDown() }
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

    private class HeldContinuations : CoroutineDispatcher() {
        private val queued=LinkedBlockingQueue<Runnable>()
        override fun dispatch(context:CoroutineContext,block:Runnable) { queued.add(block) }
        fun take():Runnable=checkNotNull(queued.poll(5,TimeUnit.SECONDS)) { "Listing continuation was not dispatched" }
    }

    @Test fun clearAfterPublicationBeforeContinuationRejectsSuccessAndFailure() = runBlocking {
        for (failed in listOf(false,true)) {
            val dispatcher=HeldContinuations()
            val started=CountDownLatch(1);val finish=CountDownLatch(1)
            // No inherited runBlocking child: assertion failure cannot strand
            // a deliberately held continuation during test cleanup.
            val old=scope.async(dispatcher,start=CoroutineStart.UNDISPATCHED) {
                cache.get("retired") {
                    started.countDown();await(finish)
                    if(failed)throw java.io.IOException("Old listing failure")
                    listOf(1)
                }
            }
            try {
                await(started);finish.countDown()
                val continuation=dispatcher.take()
                if(!failed)assertEquals(listOf(1),cache.peek("retired"))
                else assertNull(cache.peek("retired"))
                cache.clear()
                assertEquals(listOf(2),cache.get("retired") { listOf(2) })
                continuation.run()
                val error=runCatching { old.await() }.exceptionOrNull()
                assertTrue(error is CancellationException)
                assertEquals("Listing generation retired",error?.message)
                assertEquals(listOf(2),cache.peek("retired"))
                cache.clear()
            } finally { finish.countDown();old.cancel() }
        }
    }

    @Test fun unconfinedCompletionNeverRunsCallerUnderCacheMonitor() = runBlocking {
        val start=CountDownLatch(1);val finish=CountDownLatch(1)
        val producerThread=AtomicReference<Thread>()
        val old=scope.async(Dispatchers.Unconfined,start=CoroutineStart.UNDISPATCHED) {
            val rows=cache.get("unconfined") {
                producerThread.set(Thread.currentThread());start.countDown();await(finish);listOf(7)
            }
            // Unconfined resumes inline on the actual completing worker.
            assertSame(producerThread.get(),Thread.currentThread())
            assertFalse(Thread.holdsLock(cache))
            cache.clear()
            assertNull(cache.peek("unconfined"))
            rows
        }
        try {
            await(start);finish.countDown()
            assertEquals(listOf(7),old.await())
        } finally { finish.countDown();old.cancel() }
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

    @Test fun mappedReadRetiresOnClearDuringPresentationIncludingWarmHit() = runBlocking {
        for(warm in listOf(false,true)) {
            if(warm)assertEquals(listOf(1),cache.get("owner"){listOf(1)})
            val admitted=CompletableDeferred<Unit>()
            val finish=CompletableDeferred<Unit>()
            val old=scope.async(start=CoroutineStart.UNDISPATCHED){
                cache.getMapped("owner",{if(warm)error("duplicate warm read") else listOf(1)}) { rows ->
                    admitted.complete(Unit)
                    finish.await()
                    rows.first()
                }
            }
            try {
                withTimeout(5000){admitted.await()}
                cache.clear()
                assertEquals(listOf(2),cache.get("owner"){listOf(2)})
                finish.complete(Unit)
                val error=runCatching { old.await() }.exceptionOrNull()
                assertTrue(error is CancellationException)
                assertEquals("Listing generation retired",error?.message)
                assertEquals(listOf(2),cache.peek("owner"))
            } finally { finish.complete(Unit);old.cancel();cache.clear() }
        }
    }

}
