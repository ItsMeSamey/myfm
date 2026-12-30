package dev.myfm

import java.text.DateFormat
import java.util.Date
import java.util.Locale
import org.junit.Assert.*
import org.junit.Test

class ListingDatesTest {
    @Test fun formatOnlyVisibleWideRowsWithExistingShortDate() {
        var factories=0;var timestamps=0
        val dates=ListingDates { factories++;DateFormat.getDateInstance(DateFormat.SHORT,Locale.US) }
        val expected=DateFormat.getDateInstance(DateFormat.SHORT,Locale.US)
        val time=1_735_689_600_000L
        repeat(100_000) {
            assertEquals("",dates.trailing(349,350) { timestamps++;time })
        }
        assertEquals(0,factories);assertEquals(0,timestamps)
        assertEquals("",dates.trailing(350,350) { timestamps++;null })
        assertEquals(0,factories)
        repeat(20) {
            assertEquals(expected.format(Date(time)),dates.trailing(350,350) { timestamps++;time })
        }
        assertEquals(1,factories);assertEquals(21,timestamps)
        dates.reset()
        assertEquals(expected.format(Date(0)),dates.trailing(350,350) { 0L })
        assertEquals(2,factories)
    }
}
