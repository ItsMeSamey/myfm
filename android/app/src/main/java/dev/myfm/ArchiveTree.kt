package dev.myfm

import java.io.File
import java.nio.file.Files
import me.zhanghai.android.libarchive.ArchiveEntry as Header

internal fun archivePath(raw: String): String {
    require(raw.length <= 4096 && raw.none { it.isISOControl() }) { "Invalid archive path" }
    val path = raw.replace('\\','/')
    require(!path.startsWith('/') && path.count { it == '/' } <= 128) { "Unsafe archive path" }
    val parts = path.split('/').filter { it.isNotEmpty() && it != "." }
    require(parts.none { it == ".." || it.length > 255 } && parts.firstOrNull()?.getOrNull(1) != ':') {
        "Unsafe archive path"
    }
    return parts.joinToString("/")
}

internal class ArchiveIndex {
    private val entries = LinkedHashMap<String,Entry>()
    private var remaining = 4 * 1024 * 1024

    fun add(path: String, directory: Boolean, size: Long, modified: Long) {
        if (path.isEmpty()) { require(directory); return }
        val parent = path.substringBeforeLast('/', "")
        if (parent.isNotEmpty() && entries[parent]?.directory != true) add(parent, true, 0, 0)
        val old = entries[path]
        if (old == null) {
            remaining -= path.length
            require(remaining >= 0 && entries.size < 50_000) { "Archive too large to browse" }
        } else require(old.directory && directory) { "Conflicting archive entries" }
        entries[path] = Entry(File(path), directory, if (directory) 0 else size, modified)
    }

    operator fun get(path: String): Entry = entries[path] ?: error("Missing archive entry")

    fun list(path: String): List<Entry> {
        require(path.isEmpty() || get(path).directory) { "Not an archive folder" }
        val shown=entries.values.filter { it.file.parent.orEmpty() == path }
        val direct=HashMap<String,Int>()
        for(e in shown) if(e.directory)direct[e.file.path]=0
        if(direct.isEmpty())return shown
        // The archive index is already materialized. One pass for this shown parent, never one scan per row.
        for(e in entries.values) {
            val parent=e.file.parent.orEmpty()
            direct[parent]?.let { direct[parent]=it+1 }
        }
        return shown.map { e -> if(e.directory) e.copy(directItems=direct[e.file.path]) else e }
    }
}

internal class ArchiveTree(val file: File) {
    private val selectedReceipt = LocalFileReceipt.read(file)
    private val length = selectedReceipt?.size ?: file.length()
    private val modified = selectedReceipt?.modified?.toMillis() ?: file.lastModified()
    private fun unchanged() {
        val receipt=selectedReceipt
        check(if(receipt!=null) !receipt.directory && LocalFileReceipt.read(file)==receipt
            else file.isFile && file.length()==length && file.lastModified()==modified) { "Archive changed" }
    }

    private val index by lazy {
        val result = ArchiveIndex()
        Archives.scan(file, null) { _, header, raw ->
            val type = Header.filetype(header)
            if ((type == Header.AE_IFDIR || type == Header.AE_IFREG) &&
                !Header.hardlinkIsSet(header) && Header.symlink(header) == null) {
                result.add(archivePath(raw), type == Header.AE_IFDIR,
                    if (Header.sizeIsSet(header)) Header.size(header) else -1,
                    if (Header.mtimeIsSet(header)) Header.mtime(header) * 1000L else 0)
            }
            true
        }
        unchanged()
        result
    }

    fun list(path: String): List<Entry> {
        unchanged()
        return index.list(path)
    }

    /** New selected-item read/open actions require the same captured archive and listed member. */
    fun verifyDisplayedMember(folder: String, expected: Entry) {
        val receipt = requireNotNull(selectedReceipt) { "Archive identity unavailable" }
        check(LocalFileReceipt.read(file) == receipt && expected.file.parent.orEmpty()==folder &&
            index[expected.file.path] == expected.copy(directItems=null)) { "Archive changed" }
    }

    // The caller owns the temporary parent until the reader or nested archive closes.
    fun materialize(path: String, cache: File): File {
        unchanged()
        val entries = index
        val directory = path.isEmpty() || entries[path].directory
        val name = if (path.isEmpty()) "Archive" else path.substringAfterLast('/')
        Files.createDirectories(cache.toPath())
        val temp = Files.createTempDirectory(cache.toPath(), "archive-").toFile().canonicalFile
        try {
            val selected = Archives.target(temp, name)
            if (directory) Files.createDirectory(selected.toPath())
            val output = Archives.Output(temp, 512L * 1024 * 1024)
            val prefix = if (path.isEmpty()) "" else "$path/"
            Archives.scan(file, null) { archive, header, raw ->
                val key = archivePath(raw)
                if (key.isEmpty() || key != path && (!directory || !key.startsWith(prefix))) return@scan true
                if (Header.hardlinkIsSet(header) || Header.symlink(header) != null ||
                    Header.filetype(header) !in listOf(Header.AE_IFDIR, Header.AE_IFREG)) return@scan true
                require(entries[key].directory == (Header.filetype(header) == Header.AE_IFDIR)) { "Archive changed" }
                val target = if (key == path) selected else Archives.target(selected, key.removePrefix(prefix))
                output.write(archive, header, target)
                directory
            }
            unchanged()
            check(selected.exists()) { "Missing archive entry" }
            return selected
        } catch (e: Throwable) {
            temp.deleteRecursively()
            throw e
        }
    }
}
