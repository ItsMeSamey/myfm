package dev.myfm

import android.app.Activity
import java.io.File
import java.nio.ByteBuffer
import java.nio.file.FileAlreadyExistsException
import java.nio.file.Files
import java.nio.file.StandardOpenOption.CREATE_NEW
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import me.zhanghai.android.libarchive.Archive
import me.zhanghai.android.libarchive.ArchiveEntry as Entry

object Archives {
    private val streams = setOf("gz", "bz2", "xz", "lz", "lzma", "lz4", "zst", "z")
    private val formats = streams + setOf(
        "zip", "7z", "rar", "tar", "tgz", "tbz", "tbz2", "txz", "tlz", "tzst",
        "apk", "apks", "xapk", "apkm", "aab", "jar", "war", "epub", "cbz", "cbr",
        "iso", "cab", "ar", "deb", "rpm", "cpio", "lha", "lzh", "xar", "warc"
    )

    fun supports(file: File) = file.extension.lowercase() in formats

    private fun create(file: File, stem: String, extension: String, write: (File) -> Unit): File {
        var index = 0
        while (true) {
            val suffix = if (index == 0) "" else " ($index)"
            val out = File(file.parentFile, stem + suffix + extension)
            try {
                if (extension.isNotEmpty()) Files.createFile(out.toPath()) else Files.createDirectory(out.toPath())
            } catch (_: FileAlreadyExistsException) {
                index++
                continue
            }
            try {
                write(out)
                return out
            } catch (error: Throwable) {
                out.walkBottomUp().onEnter { !Files.isSymbolicLink(it.toPath()) }.forEach { it.delete() }
                throw error
            }
        }
    }

    internal fun target(root: File, name: String): File {
        val path = name.replace('\\', '/')
        require(!path.startsWith('/') && ".." !in path.split('/') && path.getOrNull(1) != ':') {
            "Unsafe archive path: $name"
        }
        require(path.count { it == '/' } <= 128) { "Archive path too deep" }
        val out = root.resolve(path).canonicalFile
        require(out.toPath().startsWith(root.toPath())) { "Path outside archive folder" }
        return out
    }

    internal fun stem(file: File) = file.nameWithoutExtension.removeSuffix(".tar").takeUnless {
        it.isBlank() || it == "." || it == ".."
    } ?: "Archive"

    // The visitor may read the current body. Returning false finishes early.
    internal fun scan(file: File, password: String?, sourceFd: Int? = null, visit: (Long, Long, String) -> Boolean) {
        val archive = Archive.readNew()
        try {
            Archive.setCharset(archive, "UTF-8".toByteArray())
            Archive.readSupportFilterAll(archive)
            Archive.readSupportFormatAll(archive)
            if (file.extension.lowercase() in streams) Archive.readSupportFormatRaw(archive)
            if (!password.isNullOrEmpty()) Archive.readAddPassphrase(archive, password.toByteArray())
            if (sourceFd == null) Archive.readOpenFileName(archive, file.absolutePath.toByteArray(), 131072)
            else Archive.readOpenFd(archive,sourceFd,131072)
            var entries = 0
            while (true) {
                val entry = Archive.readNextHeader(archive)
                if (entry == 0L) break
                require(++entries <= 250_000) { "Too many archive entries" }
                val name = if (Archive.format(archive) == Archive.FORMAT_RAW) {
                    require(Archive.filterCount(archive) > 1) { "Invalid compressed file" }
                    stem(file)
                } else Entry.pathnameUtf8(entry) ?: Entry.pathname(entry)?.decodeToString()
                    ?: error("Missing archive path")
                if (!visit(archive, entry, name)) break
                Archive.readDataSkip(archive)
            }
        } finally { Archive.free(archive) }
    }

    internal class Output(root: File, limit: Long = Long.MAX_VALUE, private val extraction: ExtractionDestination? = null) {
        private val buffer = ByteBuffer.allocate(128 * 1024)
        private var left = minOf(limit, (root.usableSpace - 64L * 1024 * 1024).coerceAtLeast(0))

        fun write(archive: Long, entry: Long, out: File) {
            require(!Entry.hardlinkIsSet(entry) && Entry.symlink(entry) == null) { "Archive links are unsupported" }
            when (Entry.filetype(entry)) {
                Entry.AE_IFDIR -> if (extraction == null) Files.createDirectories(out.toPath()) else extraction.directory(out)
                Entry.AE_IFREG -> {
                    val size = if (Entry.sizeIsSet(entry)) Entry.size(entry) else -1L
                    require(size <= left) { "Insufficient archive space" }
                    fun copy(write: (ByteArray,Int)->Unit) {
                        var written = 0L
                        while (true) {
                            buffer.clear()
                            Archive.readData(archive, buffer)
                            val count = buffer.position()
                            if (count == 0) break
                            left -= count
                            require(left >= 0) { "Insufficient archive space" }
                            write(buffer.array(),count)
                            written += count
                        }
                        check(size < 0 || written == size) { "Incomplete archive entry" }
                    }
                    if (extraction == null) {
                        Files.createDirectories(out.parentFile!!.toPath())
                        Files.newOutputStream(out.toPath(), CREATE_NEW).use { stream -> copy { bytes,count -> stream.write(bytes,0,count) } }
                    } else {
                        extraction.directory(requireNotNull(out.parentFile))
                        openAndroidGroupOutput(out).use { handle ->
                            extraction.verifyDirectory(requireNotNull(out.parentFile))
                            copy { bytes,count ->
                                val data=ByteBuffer.wrap(bytes,0,count)
                                while(data.hasRemaining()) check(handle.channel.write(data)>0) { "Incomplete extraction output" }
                            }
                            handle.channel.force(true)
                            handle.verifyNamed()
                        }
                        extraction.verifyDirectory(requireNotNull(out.parentFile))
                    }
                }
                else -> error("Unsupported entry: ${out.name}")
            }
        }
    }

    /** Created directory names are owned only after an exact no-follow receipt; unknown names are never adopted or deleted. */
    internal class ExtractionDestination(val root: File) {
        private val owned = linkedMapOf<File,String>()
        private fun identity(file: File): String {
            val checked = requireNotNull(LocalFileReceipt.read(file)) { "Extraction directory unavailable" }
            check(checked.directory && file.canonicalFile == file) { "Extraction directory changed" }
            return checked.key
        }
        init { owned[root] = identity(root) }
        fun verifyDirectory(folder: File) {
            require(folder.toPath().startsWith(root.toPath())) { "Extraction path outside destination" }
            var current=folder
            while(true) {
                check(owned[current] == identity(current)) { "Extraction directory changed" }
                if(current==root)break
                current=requireNotNull(current.parentFile)
            }
        }
        fun directory(folder: File) {
            require(folder.toPath().startsWith(root.toPath())) { "Extraction path outside destination" }
            if(folder in owned) return verifyDirectory(folder)
            val parent=requireNotNull(folder.parentFile)
            directory(parent)
            // CREATE_NEW directory: any foreign existing path fails rather than becoming owned.
            Files.createDirectory(folder.toPath())
            val key=identity(folder)
            verifyDirectory(parent)
            owned[folder]=key
            verifyDirectory(folder)
        }
    }

    /** Keep a partial owned output or an uncertain/replaced name for inspection; never recursively unlink by path. */
    internal fun extractionFolder(file: File, verifySource: () -> Unit, write: (ExtractionDestination)->Unit): File {
        val absolute=file.absoluteFile
        val parent=requireNotNull(absolute.parentFile)
        val original=requireNotNull(LocalFileReceipt.read(parent)) { "Destination folder unavailable" }
        check(original.directory && parent.canonicalFile==parent) { "Destination folder changed" }
        fun verifyParent() {
            val observed=LocalFileReceipt.read(parent)
            check(observed?.directory==true && observed.key==original.key && parent.canonicalFile==parent) { "Destination folder changed" }
        }
        var index=0
        while(true) {
            val suffix=if(index==0) "" else " ($index)"
            val root=parent.resolve(stem(absolute)+suffix)
            verifySource(); verifyParent()
            try { Files.createDirectory(root.toPath()) } catch (_:FileAlreadyExistsException) { index++; continue }
            try {
                val destination=ExtractionDestination(root)
                verifyParent(); destination.verifyDirectory(root)
                write(destination)
                verifySource(); verifyParent(); destination.verifyDirectory(root)
                return root
            } catch (e:Exception) {
                if (e is kotlinx.coroutines.CancellationException) throw e
                throw java.io.IOException("Extraction incomplete; inspect ${root.name}",e)
            }
        }
    }

    fun extract(file: File, password: String?, displayed: LocalFileReceipt? = null): File {
        val expected=displayed ?: requireNotNull(LocalFileReceipt.read(file)) { "Archive unavailable" }
        check(!expected.directory && LocalFileReceipt.read(file)==expected) { "Archive changed" }
        val raw=android.system.Os.open(file.path,android.system.OsConstants.O_RDONLY or android.system.OsConstants.O_NOFOLLOW,0)
        val descriptor=try { android.os.ParcelFileDescriptor.dup(raw) } finally { android.system.Os.close(raw) }
        descriptor.use { source ->
            val original=android.system.Os.fstat(source.fileDescriptor)
            fun verifySource() {
                val held=android.system.Os.fstat(source.fileDescriptor)
                val named=android.system.Os.lstat(file.path)
                check(android.system.OsConstants.S_ISREG(held.st_mode) && android.system.OsConstants.S_ISREG(named.st_mode) &&
                    held.st_dev==original.st_dev && held.st_ino==original.st_ino && named.st_dev==held.st_dev && named.st_ino==held.st_ino &&
                    held.st_size==original.st_size && held.st_mtime==original.st_mtime && held.st_ctime==original.st_ctime &&
                    LocalFileReceipt.read(file)==expected) { "Archive changed" }
            }
            verifySource()
            return extractionFolder(file,::verifySource) { destination ->
                val output=Output(destination.root,extraction=destination)
                scan(file,password,source.fd) { archive,entry,name ->
                    output.write(archive,entry,destination.root.resolve(archivePath(name)))
                    true
                }
            }
        }
    }

    fun zip(file: File) = create(file, file.name, ".zip") { out ->
        ZipOutputStream(out.outputStream().buffered()).use { zip ->
            file.walkTopDown().onFail { _, error -> throw error }.forEach { item ->
                require(!Files.isSymbolicLink(item.toPath())) { "Cannot ZIP a symbolic link" }
                val name = item.relativeTo(file.parentFile!!).invariantSeparatorsPath
                zip.putNextEntry(ZipEntry(if (item.isDirectory) "$name/" else name).apply {
                    time = item.lastModified()
                })
                if (!item.isDirectory) item.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
            }
        }
    }

    val writers = listOf("zip","7z","tar","tar.gz","tar.xz","tar.zst")

    fun compress(file: File, format: String): File {
        require(format in writers)
        if (format == "zip") return zip(file)
        return create(file,file.name,".$format") { out ->
            val writer = Archive.writeNew()
            try {
                Archive.setCharset(writer,"UTF-8".toByteArray())
                if (format == "7z") Archive.writeSetFormat7zip(writer)
                else Archive.writeSetFormatPaxRestricted(writer)
                when (format) {
                    "tar.gz" -> Archive.writeAddFilterGzip(writer)
                    "tar.xz" -> Archive.writeAddFilterXz(writer)
                    "tar.zst" -> Archive.writeAddFilterZstd(writer)
                }
                Archive.writeOpenFileName(writer,out.absolutePath.toByteArray())
                val buffer = ByteBuffer.allocate(128 * 1024)
                file.walkTopDown().onFail { _,error -> throw error }.forEach { item ->
                    require(!Files.isSymbolicLink(item.toPath())) { "Cannot compress links" }
                    val directory = item.isDirectory
                    require(directory || item.isFile) { "Unsupported file type" }
                    val entry = Entry.new2(writer)
                    try {
                        Entry.setPathnameUtf8(entry,item.relativeTo(file.parentFile!!).invariantSeparatorsPath)
                        Entry.setFiletype(entry,if (directory) Entry.AE_IFDIR else Entry.AE_IFREG)
                        Entry.setPerm(entry,if (directory) 493 else 420)
                        Entry.setMtime(entry,item.lastModified()/1000,0)
                        val length = if (directory) 0L else item.length()
                        Entry.setSize(entry,length)
                        Archive.writeHeader(writer,entry)
                        if (!directory) item.inputStream().use { input ->
                            var left = length
                            while (left > 0) {
                                val n = input.read(buffer.array(),0,minOf(buffer.capacity().toLong(),left).toInt())
                                check(n > 0) { "File changed during compression" }
                                buffer.clear()
                                buffer.limit(n)
                                Archive.writeData(writer,buffer)
                                check(!buffer.hasRemaining()) { "Incomplete archive write" }
                                left -= n
                            }
                        }
                        Archive.writeFinishEntry(writer)
                    } finally { Entry.free(entry) }
                }
                Archive.writeClose(writer)
            } finally { Archive.free(writer) }
        }
    }

    internal interface GroupOutput : java.io.Closeable {
        val channel: java.nio.channels.FileChannel
        fun verifyNamed()
    }

    /** Exact kernel CREATE_NEW descriptor; verify the named result still refers to this FD. */
    private fun openAndroidGroupOutput(file: File): GroupOutput {
        val raw = try {
            android.system.Os.open(file.path,android.system.OsConstants.O_CREAT or android.system.OsConstants.O_EXCL or android.system.OsConstants.O_NOFOLLOW or android.system.OsConstants.O_WRONLY,438)
        } catch (e: android.system.ErrnoException) {
            if (e.errno == android.system.OsConstants.EEXIST) throw FileAlreadyExistsException(file.path)
            throw java.io.IOException(e.message,e)
        }
        val descriptor = try { android.os.ParcelFileDescriptor.dup(raw) }
            catch (e: Exception) { throw java.io.IOException("Archive output retained: ${file.name}",e) }
            finally { android.system.Os.close(raw) }
        val stream=android.os.ParcelFileDescriptor.AutoCloseOutputStream(descriptor)
        try {
            val original=android.system.Os.fstat(descriptor.fileDescriptor)
            check(android.system.OsConstants.S_ISREG(original.st_mode)) { "Unsupported archive output" }
            return object : GroupOutput {
                override val channel = stream.channel
                override fun verifyNamed() {
                    val actual=android.system.Os.fstat(descriptor.fileDescriptor)
                    val named=android.system.Os.lstat(file.path)
                    check(actual.st_dev==original.st_dev && actual.st_ino==original.st_ino && named.st_dev==actual.st_dev &&
                        named.st_ino==actual.st_ino && android.system.OsConstants.S_ISREG(named.st_mode) && named.st_size==actual.st_size) { "Archive output name changed" }
                }
                override fun close() = stream.close()
            }.also { it.verifyNamed() }
        } catch (e: Exception) { stream.close();throw java.io.IOException("Archive output retained: ${file.name}",e) }
    }

    /** One output for the entire selection, with no overwrite or partial-subset fallback. */
    internal fun compressGroup(files: List<File>, format: String, displayed: List<LocalFileReceipt>? = null,
            openOutput: (File)->GroupOutput = ::openAndroidGroupOutput): File {
        require(files.isNotEmpty() && format in writers)
        if (displayed != null) {
            check(displayed.size == files.size) { "Selected source count changed" }
            for (i in files.indices) {
                val file = files[i]
                check(LocalFileReceipt.read(file)==displayed[i]) { "Selected source changed: ${file.path}" }
            }
        }
        val parent = requireNotNull(files.first().absoluteFile.parentFile)
        require(parent.canonicalFile == parent && files.all { it.isAbsolute && it.parentFile == parent } &&
            files.map { it.name }.distinct().size == files.size) { "Select items in the same folder" }
        data class Stamp(val key: String, val directory: Boolean, val size: Long, val modified: java.nio.file.attribute.FileTime)
        fun stamp(file: File): Stamp {
            val a = Files.readAttributes(file.toPath(),java.nio.file.attribute.BasicFileAttributes::class.java,java.nio.file.LinkOption.NOFOLLOW_LINKS)
            require((a.isDirectory || a.isRegularFile) && a.fileKey() != null && file.canonicalFile == file) { "Unsupported source: ${file.name}" }
            return Stamp(a.fileKey()!!.toString(),a.isDirectory,a.size(),a.lastModifiedTime())
        }
        val parentStamp = stamp(parent)
        val snapshot = LinkedHashMap<File,Stamp>()
        for (source in files) source.walkTopDown().onEnter { f -> stamp(f).directory }.onFail { _,e -> throw e }.forEach { item ->
            check(snapshot.put(item,stamp(item)) == null) { "Overlapping sources" }
            target(parent,item.relativeTo(parent).invariantSeparatorsPath)
        }
        if (displayed != null) for (i in files.indices) {
            val file = files[i]
            val receipt = displayed[i]
            val actual = snapshot[file]
            check(actual != null && actual.key==receipt.key && actual.directory==receipt.directory &&
                actual.size==receipt.size && actual.modified==receipt.modified) {
                "Selected source changed during preflight: ${file.path}"
            }
        }
        val base = if (files.size == 1) files.first().name else "Archive"
        var index = 0
        var output: File
        lateinit var owned: GroupOutput
        while (true) {
            val suffix = if (index == 0) "" else " ($index)"
            output = parent.resolve("$base$suffix.$format")
            try {
                check(stamp(parent).key == parentStamp.key) { "Destination folder changed" }
                check(files.all { stamp(it) == snapshot[it] }) { "Selected source changed before output" }
                owned = openOutput(output)
                break
            } catch (_: FileAlreadyExistsException) { index++ }
        }
        try { owned.use { handle ->
            val stream = handle.channel
            val buffer = ByteBuffer.allocate(128*1024)
            fun body(item: File, expected: Stamp, write: (ByteBuffer)->Unit) {
                check(stamp(item) == expected) { "Source changed: ${item.name}" }
                if (!expected.directory) Files.newInputStream(item.toPath(),java.nio.file.LinkOption.NOFOLLOW_LINKS).use { input ->
                    var remaining = expected.size
                    while (remaining > 0) {
                        val n = input.read(buffer.array(),0,minOf(buffer.capacity().toLong(),remaining).toInt())
                        check(n > 0) { "Incomplete source" }
                        buffer.clear(); buffer.limit(n); write(buffer); remaining -= n
                    }
                    check(input.read() == -1) { "Source grew" }
                }
                check(stamp(item) == expected) { "Source changed: ${item.name}" }
            }
            if (format == "zip") {
                val sink = java.nio.channels.Channels.newOutputStream(stream)
                val nonClosing = object : java.io.FilterOutputStream(sink) {
                    override fun write(bytes: ByteArray,off: Int,len: Int) = out.write(bytes,off,len)
                    override fun close() = flush()
                }
                ZipOutputStream(nonClosing.buffered()).use { zip ->
                    for ((item,expected) in snapshot) {
                        val name = item.relativeTo(parent).invariantSeparatorsPath
                        zip.putNextEntry(ZipEntry(if (expected.directory) "$name/" else name).apply { time = expected.modified.toMillis() })
                        body(item,expected) { bytes -> zip.write(bytes.array(),0,bytes.remaining()) }
                        zip.closeEntry()
                    }
                }
            } else {
                val writer = Archive.writeNew()
                try {
                    Archive.setCharset(writer,"UTF-8".toByteArray())
                    if (format == "7z") Archive.writeSetFormat7zip(writer) else Archive.writeSetFormatPaxRestricted(writer)
                    when(format) {
                        "tar.gz" -> Archive.writeAddFilterGzip(writer)
                        "tar.xz" -> Archive.writeAddFilterXz(writer)
                        "tar.zst" -> Archive.writeAddFilterZstd(writer)
                    }
                    // A regular file callback must not pad a compressed stream to a tape block.
                    Archive.writeSetBytesInLastBlock(writer,1)
                    Archive.writeOpen(writer,stream,null,{ _,out,bytes -> while(bytes.hasRemaining()) out.write(bytes) },null)
                    for ((item,expected) in snapshot) {
                        val entry = Entry.new2(writer)
                        try {
                            Entry.setPathnameUtf8(entry,item.relativeTo(parent).invariantSeparatorsPath)
                            Entry.setFiletype(entry,if(expected.directory) Entry.AE_IFDIR else Entry.AE_IFREG)
                            Entry.setPerm(entry,if(expected.directory) 493 else 420)
                            Entry.setMtime(entry,expected.modified.toMillis()/1000,0)
                            Entry.setSize(entry,if(expected.directory) 0L else expected.size)
                            Archive.writeHeader(writer,entry)
                            body(item,expected) { bytes -> Archive.writeData(writer,bytes);check(!bytes.hasRemaining()) }
                            Archive.writeFinishEntry(writer)
                        } finally { Entry.free(entry) }
                    }
                    Archive.writeClose(writer)
                } finally { Archive.free(writer) }
            }
            check(snapshot.all { (file,expected) -> stamp(file) == expected } && stamp(parent).key == parentStamp.key) { "Source or destination changed" }
            handle.verifyNamed()
            stream.force(true)
            handle.verifyNamed()
        } } catch (e: Exception) { throw java.io.IOException("Archive incomplete; retained ${output.name}: ${e.message ?: "write failed"}",e) }
        return output
    }

    fun install(activity: Activity, file: File) = installPackage(activity, file)
}
