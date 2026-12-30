package dev.myfm

import java.text.DateFormat
import java.util.Date

/** Only bound rows need a formatted date; a narrow viewport needs none. */
internal class ListingDates(private val factory: () -> DateFormat = {
    DateFormat.getDateInstance(DateFormat.SHORT)
}) {
    private var formatter: DateFormat? = null
    fun reset() { formatter=null }
    fun trailing(width:Int, minWidth:Int, timestamp:()->Long?):String {
        if (width < minWidth) return ""
        val millis=timestamp() ?: return ""
        val active=formatter ?: factory().also { formatter=it }
        return active.format(Date(millis))
    }
}
