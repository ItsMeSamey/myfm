package dev.myfm

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import dev.myfm.centeral.PARTITION
import dev.myfm.centeral.TRASH
import org.json.JSONObject
import java.io.*
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardOpenOption.WRITE
import java.nio.file.attribute.BasicFileAttributes
import java.security.MessageDigest

data class Partition(val device: String, val filesystem: String, val bytes: Long,
                     val mounted: Boolean, val canUnmount: Boolean) {
    companion object {
        internal fun parse(json: String): Partition {
            val data = JSONObject(json)
            fun label(key: String) = (data.get(key) as String).also {
                require(it.length in 1..128 && it.none(Char::isISOControl))
            }
            val mounted = data.get("mounted") as Boolean
            return Partition(label("device"),label("filesystem"),data.getLong("bytes").also { require(it >= 0) },
                mounted, mounted && data.opt("canUnmount") == true)
        }
    }
}

data class RemoteEntry(val uri: Uri, val name: String, val directory: Boolean, val size: Long,
                       val mime: String, val flags: Int, val partition: Partition? = null,
                       val trashed: Boolean = false, val trashable: Boolean = false)

private fun validName(name: String) {
    require(name.isNotBlank() && name != "." && name != ".." &&
        name.none { it == '/' || it == '\\' || it.isISOControl() }) { "Invalid file name" }
}

internal data class Item<T>(val ref: T, val id: Any, val name: String, val dir: Boolean,
                            val size: Long, val mime: String = "application/octet-stream",
                            val deletable: Boolean = true)

internal interface Store<T> {
    fun info(ref: T): Item<T>
    fun children(dir: T): List<Item<T>>
    fun create(dir: T, source: Item<*>): Item<T>
    fun read(ref: T): InputStream
    fun write(ref: T): OutputStream
    fun remove(ref: T)
}

internal object LocalStore : Store<File> {
    override fun info(ref: File): Item<File> {
        val file = ref.absoluteFile
        require(file == file.canonicalFile) { "Cannot transfer symbolic links" }
        val attrs = Files.readAttributes(file.toPath(), BasicFileAttributes::class.java, NOFOLLOW_LINKS)
        require(attrs.isDirectory || attrs.isRegularFile) { "Cannot transfer special files" }
        val parent = file.parent
        val mutable = parent != null && file.path !in setOf("/storage", "/sdcard", "/storage/emulated") &&
            parent !in setOf("/storage", "/storage/emulated")
        return Item(file, attrs.fileKey() ?: file, file.name, attrs.isDirectory,
            if (attrs.isDirectory) -1 else attrs.size(), deletable = mutable)
    }
    override fun children(dir: File) = (dir.listFiles() ?: throw IOException("Cannot list $dir")).map(::info)
    override fun create(dir: File, source: Item<*>) = info(FileOps.create(dir, source.name, source.dir))
    override fun read(ref: File): InputStream = Files.newInputStream(ref.toPath(), NOFOLLOW_LINKS)
    override fun write(ref: File): OutputStream = Files.newOutputStream(ref.toPath(), WRITE, NOFOLLOW_LINKS)
    override fun remove(ref: File) = Files.delete(ref.toPath())
}

class RemoteFiles(private val resolver: ContentResolver, private val checkAccess: () -> Unit = {}) {
    fun root(tree: Uri): Uri = Docs.buildDocumentUriUsingTree(tree, Docs.getTreeDocumentId(tree))
    private fun isRoot(uri: Uri) = Docs.isTreeUri(uri) && uri == root(uri)

    private fun query(uri: Uri): List<RemoteEntry> {
        checkAccess()
        val columns = arrayOf(Doc.COLUMN_DOCUMENT_ID, Doc.COLUMN_DISPLAY_NAME, Doc.COLUMN_MIME_TYPE,
            Doc.COLUMN_SIZE, Doc.COLUMN_FLAGS, PARTITION, TRASH)
        val cursor = resolver.query(uri, columns, android.os.Bundle.EMPTY, null) ?: throw IOException("Provider unavailable")
        return cursor.use {
            val rows = mutableListOf<RemoteEntry>()
            val disk = it.getColumnIndex(PARTITION)
            val trash = it.getColumnIndex(TRASH)
            while (it.moveToNext()) {
                val id = requireNotNull(it.getString(0))
                val name = requireNotNull(it.getString(1))
                val mime = requireNotNull(it.getString(2))
                val ref = if (Docs.isTreeUri(uri)) Docs.buildDocumentUriUsingTree(uri,id)
                    else Docs.buildDocumentUri(requireNotNull(uri.authority), id)
                rows += RemoteEntry(ref, name, mime == Doc.MIME_TYPE_DIR,
                    if (it.isNull(3)) -1 else it.getLong(3), mime, it.getInt(4),
                    if (disk >= 0 && !it.isNull(disk)) Partition.parse(it.getString(disk)) else null,
                    trash >= 0 && it.getInt(trash) == 2, trash >= 0 && it.getInt(trash) == 1)
            }
            it.extras.getString(Docs.EXTRA_ERROR)?.let { message -> throw IOException(message) }
            if (it.extras.getBoolean(Docs.EXTRA_LOADING)) throw IOException("Folder still loading. Try again.")
            rows
        }
    }

    fun list(dir: Uri) = query(Docs.buildChildDocumentsUriUsingTree(dir, Docs.getDocumentId(dir)))
    fun stat(uri: Uri): RemoteEntry = query(uri).singleOrNull()?.takeIf { it.uri == uri }
        ?: throw IOException("Document unavailable")

    private fun make(parent: Uri, name: String, mime: String): RemoteEntry {
        checkAccess()
        val uri = Docs.createDocument(resolver, parent, mime, name) ?: throw IOException("Cannot create $name")
        require(uri.authority == parent.authority && Docs.getTreeDocumentId(uri) == Docs.getTreeDocumentId(parent)
            && uri != parent && !isRoot(uri)) { "Invalid document returned by provider" }
        val entry = try { stat(uri) } catch (error: Exception) {
            throw IOException("Could not check new document. Inspect $name before retrying.", error)
        }
        if (entry.name != name || entry.directory != (mime == Doc.MIME_TYPE_DIR)) {
            removeEmpty(entry)
            throw IOException("Provider changed the requested name or type")
        }
        return entry
    }

    fun create(parent: Uri, name: String, directory: Boolean): Uri {
        validName(name)
        require(list(parent).none { it.name == name }) { "Name already exists" }
        return make(parent, name, if (directory) Doc.MIME_TYPE_DIR else "application/octet-stream").uri
    }

    fun rename(parent: Uri, uri: Uri, name: String): Uri {
        validName(name)
        require(!isRoot(uri)) { "Cannot rename a shared root" }
        val entries = list(parent)
        val old = entries.single { it.uri == uri }
        if (old.name == name) return uri
        require(entries.none { it.name == name }) { "Name already exists" }
        checkAccess()
        val result = Docs.renameDocument(resolver, uri, name) ?: throw IOException("Cannot rename ${old.name}")
        check(stat(result).name == name) { "Provider returned a different name" }
        return result
    }

    private fun removeEmpty(entry: RemoteEntry) {
        require(!isRoot(entry.uri)) { "Cannot delete a shared root" }
        if (entry.directory && list(entry.uri).isNotEmpty()) throw IOException("Folder not empty: ${entry.name}")
        checkAccess()
        if (!Docs.deleteDocument(resolver, entry.uri)) throw IOException("Cannot delete ${entry.name}")
    }

    private fun RemoteEntry.item() = Item(uri, uri.authority to Docs.getDocumentId(uri), name, directory,
        if (directory) -1 else size, mime, !isRoot(uri) && flags and Doc.FLAG_SUPPORTS_DELETE != 0)

    private val remote = object : Store<Uri> {
        override fun info(ref: Uri) = stat(ref).item()
        override fun children(dir: Uri) = list(dir).map { it.item() }
        override fun create(dir: Uri, source: Item<*>) =
            make(dir, source.name, if (source.dir) Doc.MIME_TYPE_DIR else source.mime).item()
        override fun read(ref: Uri) = resolver.openInputStream(ref) ?: throw IOException("Cannot open source")
        override fun write(ref: Uri) = resolver.openOutputStream(ref, "wt") ?: throw IOException("Cannot open destination")
        override fun remove(ref: Uri) = removeEmpty(stat(ref))
    }

    fun delete(uri: Uri) {
        for ((item) in snapshot(remote, uri, true, checkAccess).asReversed()) {
            check(remote.info(item.ref) == item) { "Document changed: ${item.name}" }
            remote.remove(item.ref)
        }
    }

    fun export(source: File, target: Uri, move: Boolean) {
        transfer(LocalStore, source, remote, target, move, export = true, checkAccess = checkAccess)
    }

    fun paste(source: Any, parent: Any, move: Boolean): Any {
        require(source is File || source is Uri)
        require(parent is File || parent is Uri)
        return when {
            source is File && parent is File -> transfer(LocalStore, source, LocalStore, parent, move, checkAccess = checkAccess)
            source is File -> transfer(LocalStore, source, remote, parent as Uri, move, checkAccess = checkAccess)
            parent is File -> transfer(remote, source as Uri, LocalStore, parent, move, checkAccess = checkAccess)
            else -> transfer(remote, source as Uri, remote, parent as Uri, move, checkAccess = checkAccess)
        }
    }
}

private data class Node<T>(val item: Item<T>, val parent: Int)

// Snapshot before creation. Opaque document IDs can repeat across overlapping tree grants.
private fun <T> snapshot(store: Store<T>, source: T, moving: Boolean, checkAccess: () -> Unit): List<Node<T>> {
    checkAccess()
    val nodes = arrayListOf(Node(store.info(source), -1))
    val ids = HashSet<Any>()
    var i = 0
    while (i < nodes.size) {
        checkAccess()
        val item = nodes[i].item
        validName(item.name)
        require(ids.add(item.id)) { "Duplicate or cyclic entry: ${item.name}" }
        require(!moving || item.deletable) { "Cannot delete ${item.name}" }
        if (item.dir) {
            val names = HashSet<String>()
            for (child in store.children(item.ref)) {
                require(names.add(child.name)) { "Duplicate name: ${child.name}" }
                nodes += Node(child, i)
            }
        }
        i++
    }
    return nodes
}

internal fun <S,D> transfer(from: Store<S>, source: S, to: Store<D>, parent: D, move: Boolean, export: Boolean = false,
                            checkAccess: () -> Unit = {}): D {
    checkAccess()
    val target = to.info(parent)
    if (export) require(!target.dir && target.size == 0L && !from.info(source).dir) {
        "Choose a new empty document for one file"
    } else require(target.dir) { "Choose a destination folder" }
    val tree = snapshot(from, source, move, checkAccess)
    require(tree.none { it.item.id == target.id }) { "Cannot paste into itself" }
    val name = tree.first().item.name
    if (!export) {
        val exists = if (parent is File) Files.exists(parent.resolve(name).toPath(), NOFOLLOW_LINKS)
            else to.children(parent).any { it.name == name }
        require(!exists) { "Name already exists" }
    }
    val created = ArrayList<Item<D>>()
    val hashes = HashMap<Int,ByteArray>()
    val buffer = ByteArray(256 * 1024)
    fun stream(input: InputStream, output: OutputStream?, size: Long): ByteArray = input.use {
        val digest = MessageDigest.getInstance("SHA-256")
        var count = 0L
        while (true) {
            if (Thread.currentThread().isInterrupted) throw InterruptedIOException()
            checkAccess()
            val n = it.read(buffer)
            if (n < 0) break
            count += n
            if (n == 0 || size >= 0 && count > size) throw IOException("Unexpected file length")
            digest.update(buffer, 0, n)
            if (output != null) {
                checkAccess()
                output.write(buffer, 0, n)
            }
        }
        if (size >= 0 && count != size) throw IOException("Incomplete file")
        digest.digest()
    }

    try {
        for ((i, node) in tree.withIndex()) {
            val item = node.item
            val dir = if (node.parent < 0) parent else created[node.parent].ref
            checkAccess()
            val dest = if (export) to.info(parent) else to.create(dir, item)
            require(!export || dest == target) { "Destination changed" }
            require(dest.dir || dest.size <= 0) { "Destination not empty" }
            created += dest
            if (!item.dir) {
                checkAccess()
                hashes[i] = to.write(dest.ref).use { stream(from.read(item.ref), it, item.size) }
            }
        }
        for ((i, dest) in created.withIndex()) {
            checkAccess()
            val item = tree[i].item
            val actual = to.info(dest.ref)
            check(actual.id == dest.id && actual.name == dest.name && actual.dir == item.dir) { "Destination changed" }
            if (!item.dir) check(stream(to.read(dest.ref), null, item.size).contentEquals(hashes[i])) {
                "Verification failed: ${item.name}"
            }
        }
    } catch (error: Exception) {
        for (dest in created.asReversed()) try {
            checkAccess()
            check(to.info(dest.ref).id == dest.id) { "Destination replaced" }
            checkAccess()
            to.remove(dest.ref)
        } catch (cleanup: Exception) { if (error !== cleanup) error.addSuppressed(cleanup) else throw error }
        if (error.suppressed.isNotEmpty()) throw IOException("Copy failed. Check partial files in $name.", error)
        throw error
    }

    // Never roll back a verified destination once source cleanup may have begun.
    if (move) try {
        for (i in tree.indices.reversed()) {
            checkAccess()
            val item = tree[i].item
            check(from.info(item.ref) == item) { "Source changed" }
            if (!item.dir) check(stream(from.read(item.ref), null, item.size).contentEquals(hashes[i])) { "Source changed" }
            else check(from.children(item.ref).isEmpty()) { "Source folder changed" }
            checkAccess()
            from.remove(item.ref)
        }
    } catch (error: Exception) {
        throw IOException("Copy verified. Move incomplete. Check the source: ${error.message}", error)
    }
    return created.first().ref
}
