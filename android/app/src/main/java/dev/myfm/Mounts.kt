package dev.myfm

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract as Docs
import org.json.JSONArray

internal data class Location(val uri: Uri, val name: String)
internal data class Mount(val tree: Uri, val path: List<Location>) {
    val current get() = path.last()
    fun enter(entry: RemoteEntry) = copy(path=path + Location(entry.uri,entry.name))
    fun parent() = if (path.size == 1) null else copy(path=path.dropLast(1))
    fun encode() = JSONArray().put(tree.toString()).also { array ->
        for (item in path) array.put(JSONArray().put(item.uri.toString()).put(item.name))
    }
    companion object {
        fun decode(data: JSONArray?): Mount? {
            if (data == null) return null
            val tree = Uri.parse(data.getString(0))
            require(tree.scheme == "content" && Docs.isTreeUri(tree) && data.length() > 1)
            return Mount(tree,(1 until data.length()).map {
                val row = data.getJSONArray(it)
                val uri = Uri.parse(row.getString(0))
                require(uri == Docs.buildDocumentUriUsingTree(tree,Docs.getDocumentId(uri)))
                Location(uri,row.getString(1))
            })
        }
    }
}

internal class Mounts(private val context: Context) {
    private val prefs = context.getSharedPreferences("mounts",Context.MODE_PRIVATE)
    fun all(): List<Mount> = context.contentResolver.persistedUriPermissions.mapNotNull { grant ->
        if (!grant.isReadPermission || !Docs.isTreeUri(grant.uri)) return@mapNotNull null
        val label = prefs.getString(grant.uri.toString(),null) ?: return@mapNotNull null
        Mount(grant.uri,listOf(Location(Docs.buildDocumentUriUsingTree(grant.uri,Docs.getTreeDocumentId(grant.uri)),label)))
    }.sortedBy { it.current.name }
    fun add(tree: Uri, name: String) = prefs.edit().putString(tree.toString(),name).apply()
    fun forget(tree: Uri) {
        context.contentResolver.releasePersistableUriPermission(tree,
            android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        prefs.edit().remove(tree.toString()).apply()
    }
}
