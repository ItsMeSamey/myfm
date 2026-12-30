package dev.myfm

/** Main-thread FIFO. Only queued work can be paused or cancelled; running work owns its effect. */
internal class FileOperationQueue {
    enum class State(val caption: String) {
        QUEUED("Queued"), PAUSED("Paused"), RUNNING("Running"),
        COMPLETED("Completed"), FAILED("Failed"), CANCELLED("Cancelled")
    }
    data class Record(val id: Long, val label: String, val state: State, val error: String? = null)
    class Work internal constructor(val id: Long, val label: String,
        val run: () -> Unit, val done: () -> Unit, val settled: () -> Unit, val cancelled: () -> Unit) {
        internal var state = State.QUEUED
    }

    private var sequence = 0L
    private val waiting = ArrayDeque<Work>()
    private val history = ArrayDeque<Record>()
    private var active: Work? = null
    val busy get() = active != null || waiting.isNotEmpty()
    fun enqueue(label: String, run: () -> Unit, done: () -> Unit = {}, settled: () -> Unit = {}, cancelled: () -> Unit = {}): Work =
        Work(++sequence,label,run,done,settled,cancelled).also(waiting::addLast)

    fun startNext(): Work? {
        if (active != null) return null
        // Pausing a queued item leaves it in its original position, but eligible later work can run.
        val next = waiting.firstOrNull { it.state == State.QUEUED } ?: return null
        waiting.remove(next)
        next.state = State.RUNNING
        active = next
        return next
    }

    fun pause(id: Long): Boolean = change(id,State.QUEUED,State.PAUSED)
    fun resume(id: Long): Boolean = change(id,State.PAUSED,State.QUEUED)
    private fun change(id: Long, from: State, to: State): Boolean {
        val item = waiting.firstOrNull { it.id == id && it.state == from } ?: return false
        item.state = to
        return true
    }

    fun cancel(id: Long): Boolean {
        val item = waiting.firstOrNull { it.id == id } ?: return false
        waiting.remove(item)
        record(item,State.CANCELLED)
        item.cancelled()
        return true
    }

    fun finish(work: Work, error: String? = null) {
        check(active === work)
        active = null
        record(work,if(error == null) State.COMPLETED else State.FAILED,error)
    }

    private fun record(work: Work, state: State, error: String? = null) {
        history.addFirst(Record(work.id,work.label,state,error))
        if (history.size > 32) history.removeLast()
    }

    fun records(): List<Record> = buildList {
        active?.let { add(Record(it.id,it.label,State.RUNNING)) }
        for (item in waiting) add(Record(item.id,item.label,item.state))
        addAll(history)
    }
}
