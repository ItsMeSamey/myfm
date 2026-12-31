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
    private var paused = 0
    // Paused work still owns its reservations, but cannot block unrelated
    // foreground writes. The toolbar asks this for every visible pane.
    val hasRunnableWork get() = active != null || waiting.size > paused
    val busy get() = active != null || waiting.isNotEmpty()
    val hasRecords get() = busy || history.isNotEmpty()

    // FIFO insertion assigns increasing IDs. Pause/resume never reorder the
    // deque, and removing a job leaves the remaining IDs sorted.
    private fun waitingIndex(id: Long) = waiting.binarySearch { it.id.compareTo(id) }

    fun record(id: Long): Record? {
        val current = active?.takeIf { it.id == id } ?: waiting.getOrNull(waitingIndex(id))
        return if (current != null) Record(current.id,current.label,current.state)
            else history.firstOrNull { it.id == id }
    }

    fun enqueue(label: String, run: () -> Unit, done: () -> Unit = {}, settled: () -> Unit = {}, cancelled: () -> Unit = {}): Work =
        Work(++sequence,label,run,done,settled,cancelled).also(waiting::addLast)

    fun startNext(): Work? {
        if (active != null || waiting.size == paused) return null
        // Pausing a queued item leaves it in its original position, but eligible later work can run.
        val index = waiting.indexOfFirst { it.state == State.QUEUED }
        if (index < 0) return null
        val next = waiting.removeAt(index)
        next.state = State.RUNNING
        active = next
        return next
    }

    fun pause(id: Long): Boolean = change(id,State.QUEUED,State.PAUSED)
    fun resume(id: Long): Boolean = change(id,State.PAUSED,State.QUEUED)
    private fun change(id: Long, from: State, to: State): Boolean {
        val item = waiting.getOrNull(waitingIndex(id)) ?: return false
        if (item.state != from) return false
        paused += if (to == State.PAUSED) 1 else -1
        item.state = to
        return true
    }

    fun cancel(id: Long): Boolean {
        val index = waitingIndex(id)
        if (index < 0) return false
        val item = waiting.removeAt(index)
        if (item.state == State.PAUSED) paused--
        record(item,State.CANCELLED)
        item.cancelled()
        return true
    }

    fun finish(work: Work, error: String? = null, interrupted: Boolean = false) {
        check(active === work)
        active = null
        record(work,when {
            interrupted -> State.CANCELLED
            error != null -> State.FAILED
            else -> State.COMPLETED
        },error)
    }

    private fun record(work: Work, state: State, error: String? = null) {
        work.state = state
        history.addFirst(Record(work.id,work.label,state,error))
        if (history.size > 32) history.removeLast()
    }

    fun records(): List<Record> = buildList(waiting.size + history.size + if (active == null) 0 else 1) {
        active?.let { add(Record(it.id,it.label,State.RUNNING)) }
        for (item in waiting) add(Record(item.id,item.label,item.state))
        addAll(history)
    }
}
