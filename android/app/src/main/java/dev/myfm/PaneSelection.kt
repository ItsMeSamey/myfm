package dev.myfm

/** A selection belongs to one live listing owner, never to its position in the pane strip. */
internal class PaneSelection<O : Any,K : Any,V : Any>(
    private val eligible: (O,V) -> Boolean = { _,_ -> true }
) {
    private data class Selected<V>(val value: V, val eligible: Boolean, val available: Boolean = true) {
        val blocked get() = !available || !eligible
    }
    private var owner: O? = null
    private val items = LinkedHashMap<K,Selected<V>>()
    private var blocked = 0
    private var anchor: K? = null
    var revision = 0L
        private set
    val size get() = items.size

    /** The toolbar only needs this constant-time admission check, never clipboard objects. */
    fun canMapAvailable(owner: O): Boolean =
        this.owner === owner && items.isNotEmpty() && blocked == 0

    private fun reset() {
        items.clear()
        blocked = 0
        anchor = null
        revision++
    }

    private fun replace(key: K, item: Selected<V>) {
        if (items.put(key,item)?.blocked == true) blocked--
        if (item.blocked) blocked++
    }

    private fun remove(key: K): Boolean {
        val item = items.remove(key) ?: return false
        if (item.blocked) blocked--
        if (anchor == key) anchor = items.keys.firstOrNull()
        revision++
        return true
    }

    fun bind(next: O) {
        if (owner === next) return
        reset()
        owner = next
    }

    fun close() {
        reset()
        owner = null
    }

    fun contains(owner: O, key: K): Boolean = this.owner === owner && key in items

    /** A null result rejects a retired listing's click; otherwise returns the new selection state. */
    fun toggle(owner: O, key: K, value: V): Boolean? {
        if (this.owner !== owner) return null
        if (remove(key)) return false
        replace(key,Selected(value,eligible(owner,value)))
        anchor = key
        revision++
        return true
    }

    /** Extend from the original selected key in the current displayed order, never from a stored position. */
    fun extend(owner: O, end: Int, rows: List<V>, keyOf: (V) -> K?): Boolean {
        if (this.owner !== owner || items.isEmpty() || end !in rows.indices) return false
        val key = keyOf(rows[end]) ?: return false
        if (key in items) return false
        // The adapter revalidates the pressed row. Only the anchor needs a lookup.
        // Search outward so a short range near the bottom is also cheap.
        var left = end - 1
        var right = end + 1
        var start = -1
        while (left >= 0 || right < rows.size) {
            if (left >= 0 && keyOf(rows[left]) == anchor) { start = left; break }
            if (right < rows.size && keyOf(rows[right]) == anchor) { start = right; break }
            if (left >= 0) left--
            if (right < rows.size) right++
        }
        if (start < 0) anchor = key
        val first = if (start < 0) end else start
        for (i in minOf(first,end)..maxOf(first,end)) {
            val v = rows[i]
            val k = if (i == end) key else keyOf(v) ?: continue
            replace(k,Selected(v,eligible(owner,v)))
        }
        revision++
        return true
    }

    fun clear(owner: O) {
        if (this.owner === owner) reset()
    }

    /** Only a successful full listing calls this. Search, cached previews and loading do not prune. */
    fun reconcile(owner: O, rows: Sequence<Pair<K,V>>, preserveMissing: (V) -> Boolean): Boolean {
        if (this.owner !== owner || items.isEmpty()) return false
        revision++
        val missing = items.keys.toMutableSet()
        for ((key,value) in rows) if (missing.remove(key)) {
            replace(key,Selected(value,eligible(owner,value)))
            // The first match wins. Avoid constructing keys for the rest of a large listing.
            if (missing.isEmpty()) return false
        }
        var removed = false
        for (key in missing) {
            val item = items.getValue(key)
            if (preserveMissing(item.value)) replace(key,item.copy(available=false))
            else { remove(key); removed = true }
        }
        return removed
    }

    /** Materialize only on the explicit action, rechecking every value through its converter.
     * No intermediate list and no partially mapped result if one conversion fails.
     */
    fun <T : Any> mapAvailable(owner: O, convert: (V) -> T?): List<T>? {
        if (!canMapAvailable(owner)) return null
        return items.values.map { convert(it.value) ?: return null }
    }

    /** Retire this selection only after all conversions and the clipboard publication succeed. */
    fun <T : Any> stageAvailable(owner: O, convert: (V) -> T?, publish: (List<T>) -> Unit): Boolean {
        val values = mapAvailable(owner,convert) ?: return false
        publish(values)
        clear(owner)
        return true
    }

    /** All or nothing: never silently copy a subset or an omitted hidden item. */
    fun available(owner: O): List<V>? =
        if (this.owner === owner && items.isNotEmpty() && items.values.all { it.available })
            items.values.map { it.value }
        else null
}

internal data class FileSelectionKey(val source: String, val id: String, val directory: Boolean, val receipt: String? = null)
