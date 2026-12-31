package dev.myfm

import android.content.Context
import android.net.Uri
import android.os.CancellationSignal
import android.provider.DocumentsContract as Docs
import org.json.JSONArray
import dev.myfm.centeral.Folders

internal data class Location(val uri: Uri, val name: String, val flags: Int? = null)
internal data class DevicePath(val tree: Uri, val path: List<Location>) {
    val current get() = path.last()
    fun enter(entry: RemoteEntry) = copy(path=path + Location(entry.uri,entry.name,entry.flags))
    fun parent() = if (path.size == 1) null else copy(path=path.dropLast(1))
    fun encode() = JSONArray().put(tree.toString()).also { array ->
        for (item in path) array.put(JSONArray().put(item.uri.toString()).put(item.name))
    }
    companion object {
        fun decode(data: JSONArray?): DevicePath? = data?.let { saved ->
            runCatching {
                val tree = Uri.parse(saved.getString(0))
                dev.myfm.centeral.linkedTreeIdentity(tree)
                require(saved.length() > 1)
                DevicePath(tree,(1 until saved.length()).map {
                    val row = saved.getJSONArray(it)
                    val uri = Uri.parse(row.getString(0))
                    require(uri == Docs.buildDocumentUriUsingTree(tree,Docs.getDocumentId(uri)))
                    Location(uri,row.getString(1))
                })
            }.getOrNull()
        }
    }
}

private val peer = Regex("[a-f0-9]{64}_[a-f0-9]{64}")

internal class DeviceCatalog(private val context: Context) {
    fun all(tree: Uri? = null, signal:CancellationSignal?=null): List<DevicePath> {
        signal?.throwIfCanceled()
        val selected=tree ?: dev.myfm.centeral.devicesTree(context,signal)
        val remote=RemoteFiles(context.contentResolver,queryCancellation=signal)
        require(selected.authority == context.packageName + ".centeral")
        val account = dev.myfm.centeral.linkedTreeIdentity(selected).account
        return remote.list(remote.root(selected)).mapNotNull { entry ->
            val key = Docs.getDocumentId(entry.uri)
            if (entry.directory && peer.matches(key) && key.startsWith(account + "_"))
                DevicePath(selected,listOf(Location(entry.uri,entry.name,entry.flags)))
            else null
        }.distinctBy { it.current.uri }.sortedBy { it.current.name.lowercase() }.also { signal?.throwIfCanceled() }
    }
}


// The mount can replace the opaque handle. Only follow a fresh listing from this peer.
internal fun RemoteFiles.changePartition(bridge: Folders, root: DevicePath, entry: RemoteEntry): RemoteEntry? {
    val disk = requireNotNull(entry.partition)
    val deviceId = Docs.getDocumentId(root.current.uri)
    val id = Docs.getDocumentId(entry.uri)
    require(root.path.size == 1 && peer.matches(deviceId) && id.substringBefore('.') == deviceId &&
        entry.uri == Docs.buildDocumentUriUsingTree(root.tree,id))
    require(!disk.mounted || disk.canUnmount)
    val op = if (disk.mounted) "unmount" else "mount"
    val result = try {
        bridge.change(op,id).also { check(it.opt("ok") == true) }
    } catch (e: Exception) {
        throw java.io.IOException("Cannot $op. Check disk authorization on ${root.current.name}.",e)
    }
    if (disk.mounted) return null
    val mountedId = result.optString("id")
    return list(root.current.uri).singleOrNull {
        Docs.getDocumentId(it.uri) == mountedId && it.partition?.mounted == true &&
            it.partition.device == disk.device
    } ?: error("Mounted. Refresh ${root.current.name} to open it.")
}


private val linkedByName = compareBy<RemoteEntry> { !it.directory }
    .thenBy(String.CASE_INSENSITIVE_ORDER) { it.name }
private val linkedBySize = Comparator<RemoteEntry> { a,b ->
    (b.partition?.bytes ?: b.size).compareTo(a.partition?.bytes ?: a.size)
}

// A cache observation may simultaneously feed several pane orders. Only
// sort a private copy. Filtering already creates one, so sort it in place.
internal fun presentLinkedEntries(entries: List<RemoteEntry>, sort: Int, hidden: Boolean): List<RemoteEntry> {
    val order = if (sort == 1) linkedBySize else linkedByName
    if (hidden) return entries.sortedWith(order)
    val visible = entries.filterTo(ArrayList()) { it.partition != null || !it.name.startsWith('.') }
    visible.sortWith(order)
    return visible
}
