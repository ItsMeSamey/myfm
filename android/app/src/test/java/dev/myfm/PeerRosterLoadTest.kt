package dev.myfm

import kotlinx.coroutines.*
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],manifest=Config.NONE)
class PeerRosterLoadTest {
    private fun await(latch:CountDownLatch)=assertTrue(latch.await(5,TimeUnit.SECONDS))

    @Test fun automaticRefreshCoalescesAndExplicitRefreshRetiresExactOriginal()=runBlocking {
        val owner=PeerRosterLoad<List<Int>>(this)
        val started=CountDownLatch(1);val finish=CountDownLatch(1);val retired=CountDownLatch(1)
        val reads=AtomicInteger();val published=mutableListOf<Result<List<Int>>>()
        val caller=Thread.currentThread()
        val cancelThread=java.util.concurrent.atomic.AtomicReference<Thread>()
        val first=owner.refresh(false,{signal->
            reads.incrementAndGet()
            signal.setOnCancelListener {
                cancelThread.set(Thread.currentThread())
                retired.countDown()
                finish.await(400,TimeUnit.MILLISECONDS)
            }
            started.countDown();await(finish)
            listOf(1) // even an uncooperative original cannot publish after retirement
        },{ published.add(it) })
        try {
            // Allow the Main dispatcher coroutine to enter its IO producer.
            yield();await(started)
            val same=owner.refresh(false,{reads.incrementAndGet();error("duplicate automatic refresh")},{ published.add(it) })
            assertSame(first,same)
            val next=owner.refresh(true,{reads.incrementAndGet();listOf(2)},{ published.add(it) })
            await(retired)
            assertNotSame(caller,cancelThread.get())
            next.join()
            assertEquals(listOf(listOf(2)),published.map { it.getOrThrow() })
            finish.countDown();first.join()
            assertEquals(2,reads.get())
            assertEquals(1,published.size)
            assertNull(owner.job)
        }finally { finish.countDown();owner.retire() }
    }

    @Test fun stoppedOwnerLateFailureNeverReplacesFreshRoster()=runBlocking {
        val owner=PeerRosterLoad<List<Int>>(this)
        val started=CountDownLatch(1);val finish=CountDownLatch(1);val canceled=CountDownLatch(1)
        val published=mutableListOf<Result<List<Int>>>()
        val retired=owner.refresh(false,{signal->
            signal.setOnCancelListener{canceled.countDown()}
            started.countDown();await(finish)
            throw java.io.IOException("obsolete offline result")
        },{ published.add(it) })
        try {
            yield();await(started);owner.retire();await(canceled)
            assertNull(owner.job)
            owner.refresh(false,{listOf(9)},{ published.add(it) }).join()
            finish.countDown();retired.join()
            assertEquals(listOf(listOf(9)),published.map { it.getOrThrow() })
        }finally{finish.countDown();owner.retire()}
    }
}
