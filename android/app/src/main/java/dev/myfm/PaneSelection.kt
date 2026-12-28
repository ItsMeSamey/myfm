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
    val size get() = items.size

    /** The toolbar only needs this constant-time admission check, never clipboard objects. */
    fun canMapAvailable(owner: O): Boolean =
        this.owner === owner && items.isNotEmpty() && blocked == 0

    private fun reset() {
        items.clear()
        blocked = 0
    }

    private fun replace(key: K, item: Selected<V>) {
        if (items.put(key,item)?.blocked == true) blocked--
        if (item.blocked) blocked++
    }

    private fun remove(key: K): Boolean {
        val item = items.remove(key) ?: return false
        if (item.blocked) blocked--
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
        return true
    }

    fun clear(owner: O) {
        if (this.owner === owner) reset()
    }

    /** Only a successful full listing calls this. Search, cached previews and loading do not prune. */
    fun reconcile(owner: O, rows: Sequence<Pair<K,V>>, preserveMissing: (V) -> Boolean): Boolean {
        if (this.owner !== owner || items.isEmpty()) return false
        val missing = items.keys.toMutableSet()
        for ((key,value) in rows) if (missing.remove(key))
            replace(key,Selected(value,eligible(owner,value)))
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

    /** All or nothing: never silently copy a subset or an omitted hidden item. */
    fun available(owner: O): List<V>? =
        if (this.owner === owner && items.isNotEmpty() && items.values.all { it.available })
            items.values.map { it.value }
        else null
}

internal data class FileSelectionKey(val source: String, val id: String, val directory: Boolean)
