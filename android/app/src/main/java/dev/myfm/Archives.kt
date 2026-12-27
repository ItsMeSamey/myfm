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
    internal fun scan(file: File, password: String?, visit: (Long, Long, String) -> Boolean) {
        val archive = Archive.readNew()
        try {
            Archive.setCharset(archive, "UTF-8".toByteArray())
            Archive.readSupportFilterAll(archive)
            Archive.readSupportFormatAll(archive)
            if (file.extension.lowercase() in streams) Archive.readSupportFormatRaw(archive)
            if (!password.isNullOrEmpty()) Archive.readAddPassphrase(archive, password.toByteArray())
            Archive.readOpenFileName(archive, file.absolutePath.toByteArray(), 131072)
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

    internal class Output(root: File, limit: Long = Long.MAX_VALUE) {
        private val buffer = ByteBuffer.allocate(128 * 1024)
        private var left = minOf(limit, (root.usableSpace - 64L * 1024 * 1024).coerceAtLeast(0))

        fun write(archive: Long, entry: Long, out: File) {
            require(!Entry.hardlinkIsSet(entry) && Entry.symlink(entry) == null) { "Archive links are unsupported" }
            when (Entry.filetype(entry)) {
                Entry.AE_IFDIR -> Files.createDirectories(out.toPath())
                Entry.AE_IFREG -> {
                    val size = if (Entry.sizeIsSet(entry)) Entry.size(entry) else -1L
                    require(size <= left) { "Insufficient archive space" }
                    Files.createDirectories(out.parentFile!!.toPath())
                    Files.newOutputStream(out.toPath(), CREATE_NEW).use { stream ->
                        var written = 0L
                        while (true) {
                            buffer.clear()
                            Archive.readData(archive, buffer)
                            val count = buffer.position()
                            if (count == 0) break
                            left -= count
                            require(left >= 0) { "Insufficient archive space" }
                            stream.write(buffer.array(), 0, count)
                            written += count
                        }
                        check(size < 0 || written == size) { "Incomplete archive entry" }
                    }
                }
                else -> error("Unsupported entry: ${out.name}")
            }
        }
    }

    fun extract(file: File, password: String?): File = create(file, stem(file), "") { folder ->
        val root = folder.canonicalFile
        val output = Output(root)
        scan(file, password) { archive, entry, name ->
            output.write(archive, entry, target(root, name))
            true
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

    fun install(activity: Activity, file: File) = installPackage(activity, file)
}
