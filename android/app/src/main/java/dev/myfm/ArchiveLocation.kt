package dev.myfm

import java.io.File
import org.json.JSONArray

// Keep member paths separate from filesystem paths. Only open nested containers on demand.
internal class ArchiveSource(val path: String, val outer: ArchiveSource? = null) {
    val name = File(path).name
    val depth: Int = (outer?.depth ?: 0) + 1
    init { require(depth <= 8) { "Too many nested archives" } }

    private var loaded: ArchiveTree? = null
    @Synchronized fun refresh() {
        loaded = null
        outer?.refresh()
    }

    @Synchronized fun tree(cache: File): ArchiveTree {
        loaded?.let { if (outer == null || it.file.exists()) return it }
        if (outer == null) {
            val expired = System.currentTimeMillis() - 86_400_000L
            cache.listFiles()?.filter { it.name.startsWith("archive-") && it.lastModified() < expired }
                ?.forEach { it.deleteRecursively() }
        }
        val file = outer?.tree(cache)?.materialize(path,cache) ?: File(path)
        return ArchiveTree(file).also { loaded = it }
    }

    fun encode(): JSONArray = (outer?.encode() ?: JSONArray()).put(path)
    fun label(): String = outer?.let { it.label() + "/" + path } ?: name
}

internal data class ArchiveLocation(val source: ArchiveSource, val folder: String = "") {
    val name get() = folder.substringAfterLast('/').ifEmpty { source.name }
    fun parent(): ArchiveLocation? = when {
        folder.isNotEmpty() -> copy(folder=folder.substringBeforeLast('/',""))
        else -> source.outer?.let { ArchiveLocation(it,source.path.substringBeforeLast('/',"")) }
    }

    fun encode(): JSONArray = source.encode().put(folder)

    companion object {
        fun decode(array: JSONArray?): ArchiveLocation? {
            if (array == null || array.length() !in 2..9) return null
            var source = ArchiveSource(array.getString(0))
            for (i in 1 until array.length()-1) source = ArchiveSource(array.getString(i),source)
            return ArchiveLocation(source,array.getString(array.length()-1))
        }
    }
}
