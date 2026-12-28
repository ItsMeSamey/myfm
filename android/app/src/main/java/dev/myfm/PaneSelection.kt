package dev.myfm

/** A selection belongs to one live listing owner, never to its position in the pane strip. */
internal class PaneSelection<O : Any,K : Any,V : Any> {
    private data class Selected<V>(val value: V, val available: Boolean = true)
    private var owner: O? = null
    private val items = LinkedHashMap<K,Selected<V>>()
    val size get() = items.size

    fun bind(next: O) {
        if (owner === next) return
        items.clear()
        owner = next
    }

    fun close() {
        items.clear()
        owner = null
    }

    fun contains(owner: O, key: K): Boolean = this.owner === owner && key in items

    /** A null result rejects a retired listing's click; otherwise returns the new selection state. */
    fun toggle(owner: O, key: K, value: V): Boolean? {
        if (this.owner !== owner) return null
        if (items.remove(key) != null) return false
        items[key] = Selected(value)
        return true
    }

    fun clear(owner: O) {
        if (this.owner === owner) items.clear()
    }

    /** Only a successful full listing calls this. Search, cached previews and loading do not prune. */
    fun reconcile(owner: O, rows: Sequence<Pair<K,V>>, preserveMissing: (V) -> Boolean): Boolean {
        if (this.owner !== owner || items.isEmpty()) return false
        val missing = items.keys.toMutableSet()
        for ((key,value) in rows) if (missing.remove(key)) items[key] = Selected(value)
        var removed = false
        for (key in missing) {
            val item = items.getValue(key)
            if (preserveMissing(item.value)) items[key] = item.copy(available=false)
            else { items.remove(key); removed = true }
        }
        return removed
    }

    fun <T : Any> mapAvailable(owner: O, convert: (V) -> T?): List<T>? =
        available(owner)?.map { convert(it) ?: return null }

    /** All or nothing: never silently copy a subset or an omitted hidden item. */
    fun available(owner: O): List<V>? =
        if (this.owner === owner && items.isNotEmpty() && items.values.all { it.available })
            items.values.map { it.value }
        else null
}

internal data class FileSelectionKey(val source: String, val id: String, val directory: Boolean)
