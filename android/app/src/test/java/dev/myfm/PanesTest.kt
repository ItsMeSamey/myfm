package dev.myfm

import org.junit.Assert.assertEquals
import org.junit.Test

class PanesTest {
    @Test fun wrapsBothWays() {
        assertEquals(0, destination(3,4,1))
        assertEquals(3, destination(0,4,-1))
        assertEquals(1, destination(3,4,2))
        assertEquals(0, destination(0,1,-1))
    }
    @Test fun upwardSkipStopsBeforeStartingPane() {
        assertEquals(1, skips(-100f,4))
        assertEquals(1, skips(55f,4))
        assertEquals(2, skips(56f,4))
        assertEquals(3, skips(900f,4))
    }
}
