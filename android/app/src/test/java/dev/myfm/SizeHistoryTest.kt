package dev.myfm

import java.io.File
import java.util.concurrent.atomic.AtomicBoolean
import org.junit.Assert.*
import org.junit.Test

class SizeHistoryTest {
    private val dir = Entry(File("/volume/a/photos"),true,0,200)
    private val history = SizeHistory(2)
    private fun save(path: String, size: Long, cancelled: Boolean = false) =
        history.save(path,listOf(dir),mapOf("photos" to size),setOf("photos"),AtomicBoolean(cancelled))

    @Test fun childBackAndSessionBoundary() {
        save("/volume/a",9876543210L)
        save("/volume/a/photos",32)
        val back = history.read("/volume/a",listOf(dir))!!
        assertEquals(9876543210L,back.sizes["photos"])
        assertTrue("photos" in back.partial)
        assertNull(SizeHistory().read("/volume/a",listOf(dir)))
        for (changed in listOf(dir.copy(modified=500),dir.copy(directory=false),dir.copy(file=File("renamed"))))
            assertTrue(history.read("/volume/a",listOf(changed))!!.sizes.isEmpty())
    }

    @Test fun cancellationAndBounds() {
        save("a",10)
        save("b",20)
        save("a",11,true)
        assertEquals(10L,history.read("a",listOf(dir))?.sizes?.get("photos"))
        save("c",30)
        assertNull(history.read("b",listOf(dir)))
        assertEquals(10L,history.read("a",listOf(dir))?.sizes?.get("photos"))
    }

    @Test fun sameTimestampReplacementDoesNotInheritSizes() {
        val receipt = LocalFileReceipt("first",true,0,java.nio.file.attribute.FileTime.fromMillis(dir.modified))
        val original = dir.copy(localReceipt=receipt)
        history.save("a",listOf(original),mapOf("photos" to 10L),emptySet(),AtomicBoolean())
        assertEquals(10L,history.read("a",listOf(original))!!.sizes["photos"])
        val replacement = original.copy(localReceipt=receipt.copy(key="second"))
        assertTrue(history.read("a",listOf(replacement))!!.sizes.isEmpty())
        assertTrue(history.read("a",listOf(dir))!!.sizes.isEmpty())
    }

    @Test fun oversizedRefreshRetiresOnlyThePreviousSnapshot() {
        save("a",10)
        save("b",20)
        val entries = listOf(dir,dir.copy(file=File("second")),dir.copy(file=File("third")))
        val sizes = entries.associate { it.file.name to 30L }
        history.save("a",entries,sizes,emptySet(),AtomicBoolean(true))
        assertEquals(10L,history.read("a",entries)!!.sizes["photos"])
        history.save("a",entries,sizes,emptySet(),AtomicBoolean())
        assertNull(history.read("a",entries))
        assertEquals(20L,history.read("b",listOf(dir))!!.sizes["photos"])
    }
}
