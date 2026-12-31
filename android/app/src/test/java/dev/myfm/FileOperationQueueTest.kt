package dev.myfm

import org.junit.Assert.*
import org.junit.Test

class FileOperationQueueTest {
    @Test fun admissionTracksOnlyActiveAndEligibleWorkWithoutReleasingPausedReservations() {
        val q=FileOperationQueue()
        val first=q.enqueue("first",{})
        val second=q.enqueue("second",{})
        assertTrue(q.pause(first.id))
        assertTrue(q.hasRunnableWork)
        assertTrue(q.pause(second.id))
        assertFalse(q.hasRunnableWork)
        assertTrue(q.busy)
        assertFalse(q.pause(first.id))
        assertTrue(q.cancel(second.id))
        assertFalse(q.hasRunnableWork)
        val foreground=q.enqueue("foreground",{})
        assertSame(foreground,q.startNext())
        assertTrue(q.hasRunnableWork)
        assertTrue(q.resume(first.id))
        assertNull(q.startNext())
        q.finish(foreground)
        assertTrue(q.hasRunnableWork)
        assertSame(first,q.startNext())
        q.finish(first)
        assertFalse(q.hasRunnableWork)
        assertFalse(q.busy)
    }

    @Test fun controlsResolveExactIdsAcrossWrappedDequeAndCancelledGaps() {
        val q=FileOperationQueue()
        val jobs=List(128){q.enqueue("same",{})}
        repeat(100){assertSame(jobs[it],q.startNext());q.finish(jobs[it])}
        val remaining=jobs.drop(100)+List(96){q.enqueue("same",{})}
        val removed=remaining.filterIndexed { i,_ -> i%3==1 }
        for(job in removed) {
            assertTrue(q.cancel(job.id))
            assertFalse(q.pause(job.id))
            assertFalse(q.cancel(job.id))
        }
        val kept=remaining-removed.toSet()
        for(job in kept.reversed()) {
            assertTrue(q.pause(job.id))
            assertEquals(FileOperationQueue.State.PAUSED,q.record(job.id)?.state)
        }
        assertNull(q.startNext())
        for(job in kept.reversed())assertTrue(q.resume(job.id))
        for(job in kept){assertSame(job,q.startNext());q.finish(job)}
        assertFalse(q.busy)
        assertNull(q.record(Long.MAX_VALUE))
        assertFalse(q.cancel(Long.MIN_VALUE))
    }

    @Test fun recordLookupTracksCurrentStateAndHistoryEviction() {
        val q=FileOperationQueue()
        assertFalse(q.hasRecords)
        val first=q.enqueue("item",{})
        assertTrue(q.hasRecords)
        assertEquals(q.records().single(),q.record(first.id))
        assertTrue(q.pause(first.id))
        assertEquals(FileOperationQueue.State.PAUSED,q.record(first.id)?.state)
        assertTrue(q.resume(first.id))
        assertSame(first,q.startNext())
        assertEquals(FileOperationQueue.State.RUNNING,q.record(first.id)?.state)
        q.finish(first,"Interrupted",interrupted=true)
        assertEquals(FileOperationQueue.State.CANCELLED,first.state)
        assertEquals("Interrupted",q.record(first.id)?.error)
        repeat(32){q.enqueue("next",{});q.finish(requireNotNull(q.startNext()))}
        assertTrue(q.hasRecords)
        assertFalse(q.busy)
        assertNull(q.record(first.id))
    }

    @Test fun fifoKeepsEveryAdmittedRequestAndExactResultAcrossPauseAndCancel() {
        val queue=FileOperationQueue()
        val calls=mutableListOf<String>()
        val a=queue.enqueue("first",{calls+="first"})
        assertSame(a,queue.startNext())
        val b=queue.enqueue("second",{calls+="second"})
        val c=queue.enqueue("third",{calls+="third"})
        val d=queue.enqueue("cancel",{calls+="cancel"})
        assertNull(queue.startNext())
        assertFalse(queue.pause(a.id));assertFalse(queue.cancel(a.id))
        assertTrue(queue.pause(b.id));assertTrue(queue.cancel(d.id))
        a.run();queue.finish(a)
        assertSame(c,queue.startNext());c.run();queue.finish(c,"Source changed: owned")
        assertNull(queue.startNext());assertTrue(queue.busy)
        assertTrue(queue.resume(b.id));assertSame(b,queue.startNext());b.run();queue.finish(b)
        assertFalse(queue.busy);assertEquals(listOf("first","third","second"),calls)
        val states=queue.records().associateBy { it.label }
        assertEquals(FileOperationQueue.State.COMPLETED,states.getValue("first").state)
        assertEquals(FileOperationQueue.State.COMPLETED,states.getValue("second").state)
        assertEquals(FileOperationQueue.State.FAILED,states.getValue("third").state)
        assertEquals("Source changed: owned",states.getValue("third").error)
        assertEquals(FileOperationQueue.State.CANCELLED,states.getValue("cancel").state)
    }

    @Test fun cancelledQueuedWorkReleasesOnlyItsReservationExactlyOnce() {
        val queue=FileOperationQueue()
        val events=mutableListOf<String>()
        val a=queue.enqueue("running",{events+="running"},settled={events+="settled running"})
        assertSame(a,queue.startNext())
        val b=queue.enqueue("move",{events+="unexpected write"},settled={events+="unexpected settlement"},
            cancelled={events+="released move"})
        assertFalse(queue.cancel(a.id));assertTrue(queue.pause(b.id))
        assertTrue(queue.cancel(b.id));assertFalse(queue.cancel(b.id))
        assertEquals(listOf("released move"),events)
        a.run();a.settled();queue.finish(a)
        assertEquals(listOf("released move","running","settled running"),events)
        assertFalse(queue.busy)
        assertEquals(FileOperationQueue.State.CANCELLED,queue.records().single{it.id==b.id}.state)
    }

    @Test fun unpausedRequestsRunInFifoAndHistoryDoesNotRetainClosures() {
        val queue=FileOperationQueue()
        val jobs=(1..40).map { queue.enqueue("$it",{}) }
        for (job in jobs) { assertSame(job,queue.startNext());queue.finish(job) }
        assertNull(queue.startNext());assertFalse(queue.busy)
        assertEquals(32,queue.records().size)
        assertEquals("40",queue.records().first().label)
    }
}
