package dev.myfm

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract as Docs
import org.json.JSONArray

internal data class Location(val uri: Uri, val name: String)
internal data class DevicePath(val tree: Uri, val path: List<Location>) {
    val current get() = path.last()
    fun enter(entry: RemoteEntry) = copy(path=path + Location(entry.uri,entry.name))
    fun parent() = if (path.size == 1) null else copy(path=path.dropLast(1))
    fun encode() = JSONArray().put(tree.toString()).also { array ->
        for (item in path) array.put(JSONArray().put(item.uri.toString()).put(item.name))
    }
    companion object {
        fun decode(data: JSONArray?): DevicePath? {
            if (data == null) return null
            val tree = Uri.parse(data.getString(0))
            require(tree.scheme == "content" && Docs.isTreeUri(tree) && data.length() > 1)
            return DevicePath(tree,(1 until data.length()).map {
                val row = data.getJSONArray(it)
                val uri = Uri.parse(row.getString(0))
                require(uri == Docs.buildDocumentUriUsingTree(tree,Docs.getDocumentId(uri)))
                Location(uri,row.getString(1))
            })
        }
    }
}

private val peer = Regex("[a-f0-9]{64}_[a-f0-9]{64}")

internal class DeviceCatalog(private val context: Context) {
    private val remote = RemoteFiles(context.contentResolver)

    fun all(tree: Uri = dev.myfm.centeral.devicesTree(context)): List<DevicePath> {
        require(tree.authority == context.packageName + ".centeral")
        val account = Docs.getTreeDocumentId(tree).removePrefix("devices_")
        return remote.list(remote.root(tree)).mapNotNull { entry ->
            val key = Docs.getDocumentId(entry.uri)
            if (entry.directory && peer.matches(key) && key.startsWith(account + "_"))
                DevicePath(tree,listOf(Location(entry.uri,entry.name)))
            else null
        }.distinctBy { it.current.uri }.sortedBy { it.current.name.lowercase() }
    }
}
