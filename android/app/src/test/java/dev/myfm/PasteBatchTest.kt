package dev.myfm

import java.io.IOException
import java.util.concurrent.CancellationException
import org.junit.Assert.*
import org.junit.Test

class PasteBatchTest {
    @Test fun partialTrashRestoreRecordsFailureAndRetainsUnprocessedEntries() {
        val queue = FileOperationQueue()
        val batch = PasteBatch(listOf("first","replaced","last"),"Move")
        val calls = mutableListOf<String>()
        val work = queue.enqueue("Move",{
            batch.run {
                calls.add(it)
                if (it == "replaced") throw IOException("Receipt changed")
            }
        })
        assertSame(work,queue.startNext())
        val failure = assertThrows(IOException::class.java) { work.run() }
        queue.finish(work,failure.message)
        assertEquals(FileOperationQueue.State.FAILED,queue.records().single().state)
        assertEquals("Move 1 of 3: Receipt changed",queue.records().single().error)
        assertEquals(listOf("first","replaced"),calls)
        assertEquals(listOf("replaced","last"),batch.remaining(true))
    }

    @Test fun cancellationAndSingleFailureKeepTheirOriginalExceptions() {
        val clips = listOf(1,2)
        val batch = PasteBatch(clips,"Copy")
        val cancel = CancellationException()
        assertSame(cancel,assertThrows(CancellationException::class.java) {
            batch.run { if (it == 2) throw cancel }
        })
        assertEquals(listOf(2),batch.remaining(false))
        val error = IOException()
        val single = PasteBatch(listOf(1),"Move")
        assertSame(error,assertThrows(IOException::class.java) { single.run { throw error } })
        assertEquals(listOf(1),single.remaining(true))
    }

    @Test fun fullCopyIsReusableAndFullMoveClearsTheClipboard() {
        val clips = listOf(1,2)
        val batch = PasteBatch(clips,"Copy")
        batch.run {}
        assertSame(clips,batch.remaining(false))
        assertNull(batch.remaining(true))
    }
}
