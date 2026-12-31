package dev.myfm

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import dev.myfm.centeral.PARTITION
import dev.myfm.centeral.TRASH
import dev.myfm.centeral.THUMBNAIL_VERSION
import dev.myfm.centeral.isCanonicalHex64
import dev.myfm.centeral.Folders
import dev.myfm.centeral.linkedTreeIdentity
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
                       val trashed: Boolean = false, val trashable: Boolean = false,
                       val thumbnailVersion: String? = null, val modifiedMillis: Long? = null)

private fun validName(name: String) {
    require(name.isNotEmpty() && name != "." && name != ".." &&
        name.none { it == '/' || it == '\\' || it.isISOControl() }) { "Invalid file name" }
}

internal data class Item<T>(val ref: T, val id: Any, val name: String, val dir: Boolean,
                            val size: Long, val mime: String = "application/octet-stream",
                            val deletable: Boolean = true, val modifiedMillis: Long? = null)

internal interface Store<T> {
    fun info(ref: T): Item<T>
    fun children(dir: T): List<Item<T>>
    fun create(dir: T, source: Item<*>): Item<T>
    fun read(ref: T): InputStream
    fun write(ref: T): OutputStream
    /** Null only when no digest was attempted. An admitted failure must propagate. */
    fun digest(item: Item<T>, expectedSize: Long): ByteArray? = null
    fun preserveFileTime(ref: T, source: Item<*>) {}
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
            if (attrs.isDirectory) -1 else attrs.size(), deletable = mutable,
            modifiedMillis = if (attrs.isRegularFile) attrs.lastModifiedTime().toMillis() else null)
    }
    override fun children(dir: File) = (dir.listFiles() ?: throw IOException("Cannot list $dir")).map(::info)
    override fun create(dir: File, source: Item<*>) = info(FileOps.create(dir, source.name, source.dir))
    override fun read(ref: File): InputStream = Files.newInputStream(ref.toPath(), NOFOLLOW_LINKS)
    override fun write(ref: File): OutputStream = Files.newOutputStream(ref.toPath(), WRITE, NOFOLLOW_LINKS)
    override fun preserveFileTime(ref: File, source: Item<*>) {
        // Match FileOps: preserve regular-file timestamps when the filesystem supports them.
        source.modifiedMillis?.let { ref.setLastModified(it) }
    }
    override fun remove(ref: File) = Files.delete(ref.toPath())
}

class RemoteFiles(private val resolver: ContentResolver, private val checkAccess: () -> Unit = {},
                  private val centeralAuthority: String? = null,
                  private val queryCancellation: android.os.CancellationSignal? = null) {
    // Only the in-app linked-device route receives this direct typed port.
    // Generic SAF providers and externally granted documents keep stream verification.
    private var linkedDigestFolders: Folders? = null
    internal constructor(resolver: ContentResolver, centeralAuthority: String, folders: Folders) :
        this(resolver,centeralAuthority=centeralAuthority) { linkedDigestFolders=folders }
    fun root(tree: Uri): Uri = Docs.buildDocumentUriUsingTree(tree, Docs.getTreeDocumentId(tree))
    private fun isRoot(uri: Uri) = Docs.isTreeUri(uri) && uri == root(uri)

    private fun query(uri: Uri): List<RemoteEntry> {
        queryCancellation?.throwIfCanceled()
        checkAccess()
        // Private capabilities belong only to our Centeral document provider.
        // Other providers may reject unknown projection columns or return
        // unsolicited values; neither makes them a Centeral capability source.
        val centeralProvider = centeralAuthority != null && uri.authority == centeralAuthority
        val baseColumns = arrayOf(Doc.COLUMN_DOCUMENT_ID, Doc.COLUMN_DISPLAY_NAME, Doc.COLUMN_MIME_TYPE,
            Doc.COLUMN_SIZE, Doc.COLUMN_FLAGS, Doc.COLUMN_LAST_MODIFIED)
        val columns = if (centeralProvider) baseColumns + arrayOf(PARTITION, TRASH, THUMBNAIL_VERSION) else baseColumns
        val cursor = resolver.query(uri, columns, android.os.Bundle.EMPTY, queryCancellation) ?: throw IOException("Provider unavailable")
        return cursor.use {
            // Providers may reorder projections or omit optional metadata.
            // Resolve the contract once per cursor, never by row position.
            val idColumn = it.getColumnIndexOrThrow(Doc.COLUMN_DOCUMENT_ID)
            val nameColumn = it.getColumnIndexOrThrow(Doc.COLUMN_DISPLAY_NAME)
            val mimeColumn = it.getColumnIndexOrThrow(Doc.COLUMN_MIME_TYPE)
            val sizeColumn = it.getColumnIndex(Doc.COLUMN_SIZE)
            val flagsColumn = it.getColumnIndex(Doc.COLUMN_FLAGS)
            val tree = Docs.isTreeUri(uri)
            val rows = mutableListOf<RemoteEntry>()
            val disk = if (centeralProvider) it.getColumnIndex(PARTITION) else -1
            val trash = if (centeralProvider) it.getColumnIndex(TRASH) else -1
            val thumb = if (centeralProvider) it.getColumnIndex(THUMBNAIL_VERSION) else -1
            val modified = it.getColumnIndex(Doc.COLUMN_LAST_MODIFIED)
            while (it.moveToNext()) {
                if ((rows.size and 63) == 0) queryCancellation?.throwIfCanceled()
                val id = requireNotNull(it.getString(idColumn))
                val name = requireNotNull(it.getString(nameColumn))
                val mime = requireNotNull(it.getString(mimeColumn))
                val ref = if (tree) Docs.buildDocumentUriUsingTree(uri,id)
                    else Docs.buildDocumentUri(requireNotNull(uri.authority), id)
                rows += RemoteEntry(ref, name, mime == Doc.MIME_TYPE_DIR,
                    if (sizeColumn < 0 || it.isNull(sizeColumn)) -1 else it.getLong(sizeColumn), mime,
                    if (flagsColumn < 0 || it.isNull(flagsColumn)) 0 else it.getInt(flagsColumn),
                    if (disk >= 0 && !it.isNull(disk)) Partition.parse(it.getString(disk)) else null,
                    trash >= 0 && it.getInt(trash) == 2, trash >= 0 && it.getInt(trash) == 1,
                    if(thumb>=0 && !it.isNull(thumb)) it.getString(thumb).takeIf(::isCanonicalHex64) else null,
                    if(modified>=0 && !it.isNull(modified)) it.getLong(modified).takeIf { v -> v > 0 } else null)
            }
            it.extras.getString(Docs.EXTRA_ERROR)?.let { message -> throw IOException(message) }
            if (it.extras.getBoolean(Docs.EXTRA_LOADING)) throw IOException("Folder still loading. Try again.")
            checkAccess()
            queryCancellation?.throwIfCanceled()
            rows
        }
    }

    fun list(dir: Uri) = query(Docs.buildChildDocumentsUriUsingTree(dir, Docs.getDocumentId(dir)))
    fun stat(uri: Uri): RemoteEntry = query(uri).singleOrNull()?.takeIf { it.uri == uri }
        ?: throw IOException("Document unavailable")

    private fun make(parent: Uri, name: String, mime: String, previous: Set<Uri> = emptySet()): RemoteEntry {
        checkAccess()
        val uri = Docs.createDocument(resolver, parent, mime, name) ?: throw IOException("Cannot create $name")
        require(uri.authority == parent.authority && Docs.getTreeDocumentId(uri) == Docs.getTreeDocumentId(parent)
            && uri != parent && !isRoot(uri) && uri !in previous) { "Invalid document returned by provider" }
        val entry = try { stat(uri) } catch (error: Exception) {
            throw IOException("Could not check new document. Inspect $name before retrying.", error)
        }
        if (entry.name != name || entry.directory != (mime == Doc.MIME_TYPE_DIR)) {
            removeEmpty(entry)
            throw IOException("Provider changed the requested name or type")
        }
        return entry
    }

    fun create(parent: Uri, name: String, directory: Boolean): Uri =
        createTyped(parent, name, if (directory) Doc.MIME_TYPE_DIR else "application/octet-stream")

    internal fun createTyped(parent: Uri, name: String, mime: String): Uri {
        validName(name)
        val previous = list(parent)
        require(previous.none { it.name == name }) { "Name already exists" }
        checkAccess()
        return make(parent, name, mime, previous.map { it.uri }.toSet()).uri
    }

    fun rename(parent: Uri, uri: Uri, name: String, displayed: RemoteEntry? = null): Uri {
        validName(name)
        require(!isRoot(uri)) { "Cannot rename a shared root" }
        val entries = list(parent)
        val old = entries.single { it.uri == uri }
        if (displayed != null) check(old == displayed && old.flags and Doc.FLAG_SUPPORTS_RENAME != 0) { "Document changed" }
        if (old.name == name) return uri
        require(entries.none { it.name == name }) { "Name already exists" }
        checkAccess()
        val result = Docs.renameDocument(resolver, uri, name) ?: throw IOException("Cannot rename ${old.name}")
        require(result.authority==uri.authority && Docs.getTreeDocumentId(result)==Docs.getTreeDocumentId(uri) &&
            entries.none { it.uri!=uri && it.uri==result }) { "Provider returned another document" }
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
        if (directory) -1 else size, mime, !isRoot(uri) && flags and Doc.FLAG_SUPPORTS_DELETE != 0, if(directory) null else modifiedMillis)

    private val remote = object : Store<Uri> {
        override fun info(ref: Uri) = stat(ref).item()
        override fun children(dir: Uri) = list(dir).map { it.item() }
        override fun create(dir: Uri, source: Item<*>) =
            make(dir, source.name, if (source.dir) Doc.MIME_TYPE_DIR else source.mime).item()
        override fun read(ref: Uri) = resolver.openInputStream(ref) ?: throw IOException("Cannot open source")
        override fun write(ref: Uri) = resolver.openOutputStream(ref, "wt") ?: throw IOException("Cannot open destination")
        override fun digest(item: Item<Uri>, expectedSize: Long): ByteArray? =
            linkedDigestFolders?.let { linkedDigest(item,expectedSize,requireNotNull(centeralAuthority),it,checkAccess,queryCancellation) }
        override fun remove(ref: Uri) = removeEmpty(stat(ref))
    }

    fun delete(uri: Uri) = deleteDisplayed(uri, null)

    internal fun deleteDisplayed(uri: Uri, expected: RemoteEntry?) {
        if (expected != null) check(stat(uri) == expected) { "Document changed" }
        for ((item) in snapshot(remote, uri, true, checkAccess).asReversed()) {
            val current = stat(item.ref)
            check(current.item() == item) { "Document changed: ${item.name}" }
            removeEmpty(current)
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

// The direct digest route has exactly the same tree/item shape as the
// private Documents provider. It cannot be selected by a generic SAF URI.
private val linkedDigestItem = Regex("[a-f0-9]{64}_[a-f0-9]{64}\\.[a-zA-Z0-9_-]{1,128}")
internal fun linkedDigest(
    item: Item<Uri>, expectedSize: Long, authority: String, folders: Folders,
    checkAccess: () -> Unit = {}, signal: android.os.CancellationSignal? = null
): ByteArray? {
    val uri=item.ref
    if (uri.authority != authority || expectedSize !in 0L..256L*1024*1024) return null
    signal?.throwIfCanceled()
    checkAccess()
    val identity=linkedTreeIdentity(uri)
    val id=Docs.getDocumentId(uri)
    val tree=Docs.buildTreeDocumentUri(authority,Docs.getTreeDocumentId(uri))
    require(uri==Docs.buildDocumentUriUsingTree(tree,id) && linkedDigestItem.matches(id) &&
        id.startsWith(identity.account+"_") && item.id==(authority to id) && !item.dir) {
        "Invalid linked verification item"
    }
    val original=folders.bind(uri)
    val row=original.stat(id,signal)
    check(row.getString("id")==id && row.getString("name")==item.name &&
        row.getString("mime")==item.mime) {
        "Linked verification item changed"
    }
    // Unsupported capability is an honest pre-attempt fallback, not a
    // reason to ignore a malformed or failed positive digest receipt.
    signal?.throwIfCanceled()
    checkAccess()
    if (!row.has("digestVersion")) return null
    check(row.getLong("size")==expectedSize && item.size==expectedSize) { "Linked digest size changed" }
    val version=row.get("digestVersion") as? String
    check(version!=null && isCanonicalHex64(version)) { "Invalid linked digest version" }
    signal?.throwIfCanceled()
    checkAccess()
    val sha=original.digest(id,expectedSize,version,signal)
    check(isCanonicalHex64(sha)) { "Invalid linked digest receipt" }
    signal?.throwIfCanceled()
    checkAccess()
    return sha.hexToByteArray()
}

// Mirror the desktop local copy-name sequence. Android's Linux local filenames use
// NAME_MAX=255 bytes; never split a UTF-8 code point when reserving the suffix.
internal class LocalCopyName(name: String, directory: Boolean, private val maxBytes: Int = 255) {
    companion object {
        const val MAX_COPIES = 100_000
        private val compound = listOf(".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4",
            ".tar.lzma", ".tar.lz", ".tar.br", ".tar.z", ".cpio.gz", ".cpio.xz")
        private val numbered = Regex("""^(.+) \(copy ([1-9][0-9]*)\)$""", RegexOption.DOT_MATCHES_ALL)
    }

    private val stem: String
    private val extension: String
    val first: Int
    init {
        val split = if (directory) name.length else {
            compound.firstOrNull { name.length > it.length && name.endsWith(it, ignoreCase = true) }
                ?.let { name.length - it.length }
                ?: name.lastIndexOf('.').takeIf { it > 0 && it + 1 < name.length }
                ?: name.length
        }
        val base = name.substring(0, split)
        extension = name.substring(split)
        val number = numbered.matchEntire(base)
        val index = number?.groupValues?.get(2)?.toIntOrNull()
        when {
            base.endsWith(" (copy)") && base.length > 7 -> {
                stem = base.dropLast(7)
                first = 2
            }
            number != null && index != null && index in 2 until MAX_COPIES -> {
                stem = number.groupValues[1]
                first = index + 1
            }
            else -> {
                stem = base
                first = 1
            }
        }
    }

    fun candidate(index: Int): String {
        require(index in first..MAX_COPIES)
        val suffix = if (index == 1) " (copy)" else " (copy $index)"
        val room = maxBytes - suffix.toByteArray(Charsets.UTF_8).size - extension.toByteArray(Charsets.UTF_8).size
        require(room > 0) { "Filename extension is too long to add a copy suffix" }
        var end = stem.length
        while (end > 0 && stem.substring(0, end).toByteArray(Charsets.UTF_8).size > room)
            end = stem.offsetByCodePoints(end, -1)
        require(end > 0) { "Filename is too long to add a copy suffix" }
        return stem.substring(0, end) + suffix + extension
    }
}

private data class Node<T>(val item: Item<T>, val parent: Int)

// Snapshot before creation. Opaque document IDs can repeat across overlapping tree grants.
private fun <T> snapshot(store: Store<T>, source: T, moving: Boolean, checkAccess: () -> Unit,
                         localNames: Boolean = false): List<Node<T>> {
    checkAccess()
    val nodes = arrayListOf(Node(store.info(source), -1))
    val ids = HashSet<Any>()
    var i = 0
    while (i < nodes.size) {
        checkAccess()
        val item = nodes[i].item
        if (localNames) FileOps.requireLocalName(item.name) else validName(item.name)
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
    // Local Linux names need not obey remote document-provider naming limits.
    val tree = snapshot(from, source, move, checkAccess, source is File && parent is File)
    require(tree.none { it.item.id == target.id }) { "Cannot paste into itself" }
    var name = tree.first().item.name
    val duplicate = !move && !export && source is File && parent is File &&
        source.absoluteFile.parentFile == parent.absoluteFile
    val names = if (duplicate) LocalCopyName(name, tree.first().item.dir) else null
    if (!export && names == null) {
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
            val dest = if (export) to.info(parent) else if (i == 0 && names != null) {
                // Reserve the root name using the filesystem's atomic no-overwrite
                // create. Retry only root name collisions, never a partial child copy.
                var result: Item<D>? = null
                for (index in names.first..LocalCopyName.MAX_COPIES) {
                    checkAccess()
                    name = names.candidate(index)
                    try {
                        result = to.create(dir, item.copy(name = name))
                        break
                    } catch (_: java.nio.file.FileAlreadyExistsException) {
                        // Another exact name won the race; it belongs to that writer.
                    }
                }
                result ?: throw IOException("No free copy name")
            } else to.create(dir, item)
            require(!export || dest == target) { "Destination changed" }
            require(dest.dir || dest.size <= 0) { "Destination not empty" }
            created += dest
            if (!item.dir) {
                checkAccess()
                hashes[i] = to.write(dest.ref).use { stream(from.read(item.ref), it, item.size) }
                to.preserveFileTime(dest.ref, item)
            }
        }
        for ((i, dest) in created.withIndex()) {
            checkAccess()
            val item = tree[i].item
            val actual = to.info(dest.ref)
            check(actual.id == dest.id && actual.name == dest.name && actual.dir == item.dir) { "Destination changed" }
            if (!item.dir) {
                val verified=to.digest(actual,item.size) ?: stream(to.read(dest.ref),null,item.size)
                check(verified.contentEquals(hashes[i])) { "Verification failed: ${item.name}" }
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
            if (!item.dir) {
                val verified=from.digest(item,item.size) ?: stream(from.read(item.ref),null,item.size)
                check(verified.contentEquals(hashes[i])) { "Source changed" }
            } else check(from.children(item.ref).isEmpty()) { "Source folder changed" }
            checkAccess()
            check(from.info(item.ref) == item) { "Source changed" }
            from.remove(item.ref)
        }
    } catch (error: Exception) {
        throw IOException("Copy verified. Move incomplete. Check the source: ${error.message}", error)
    }
    return created.first().ref
}
