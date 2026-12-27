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

internal const val SYNC_AUTHORITY = "dev.itsmesamey.mysync.documents"
private val accountRoot = Regex("devices_[a-f0-9]{64}")
private val peer = Regex("[a-f0-9]{64}_[a-f0-9]{64}")

internal fun deviceGrant(uri: Uri) = uri.authority == SYNC_AUTHORITY && Docs.isTreeUri(uri) &&
    Docs.getTreeDocumentId(uri).let { accountRoot.matches(it) || peer.matches(it) }

internal class DeviceCatalog(context: Context) {
    private val resolver = context.contentResolver
    private val remote = RemoteFiles(resolver)
    fun grants() = resolver.persistedUriPermissions.filter { it.isReadPermission && deviceGrant(it.uri) }

    fun all(): List<DevicePath> {
        val devices = linkedMapOf<String,DevicePath>()
        var failure: Exception? = null
        for (grant in grants().sortedBy { it.isWritePermission }) {
            val tree = grant.uri
            val id = Docs.getTreeDocumentId(tree)
            val root = remote.root(tree)
            try {
                val account = id.removePrefix("devices_")
                val entries = if (id == account) listOf(remote.stat(root)) else remote.list(root)
                for (entry in entries) {
                    val key = Docs.getDocumentId(entry.uri)
                    if (entry.directory && peer.matches(key) && (key == id || key.startsWith(account + "_")))
                        devices[key] = DevicePath(tree,listOf(Location(entry.uri,entry.name)))
                }
            } catch (e: Exception) { failure = e }
        }
        if (devices.isEmpty()) failure?.let { throw it }
        return devices.values.sortedBy { it.current.name.lowercase() }
    }
}
