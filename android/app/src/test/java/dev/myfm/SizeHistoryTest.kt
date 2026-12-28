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
}
