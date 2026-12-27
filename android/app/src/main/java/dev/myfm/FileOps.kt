package dev.myfm

import java.io.File
import java.io.IOException
import java.nio.file.*
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardOpenOption.CREATE_NEW
import java.nio.file.attribute.BasicFileAttributes

object FileOps {
    private fun child(parent: File, name: String): Path {
        require(name.isNotBlank() && name != "." && name != ".." && '/' !in name && '\u0000' !in name) {
            "Enter a single file name"
        }
        require(Files.isDirectory(parent.toPath(), NOFOLLOW_LINKS)) { "Choose a real folder" }
        val path = parent.absoluteFile.toPath()
        require(path == parent.canonicalFile.toPath()) { "Choose a folder without symbolic links" }
        return path.resolve(name)
    }

    private fun source(file: File): Path {
        val absolute = file.absoluteFile
        val parent = requireNotNull(absolute.parentFile) { "Cannot change the filesystem root" }
        val path = child(parent, absolute.name)
        require(path.toString() !in setOf("/storage", "/sdcard", "/storage/emulated") &&
            path.parent.toString() !in setOf("/storage", "/storage/emulated")) {
            "Cannot change a storage root"
        }
        return path
    }

    fun create(parent: File, name: String, directory: Boolean): File {
        val path = child(parent, name)
        return (if (directory) Files.createDirectory(path) else Files.createFile(path)).toFile()
    }

    fun rename(file: File, name: String): File {
        val from = source(file)
        val to = child(from.parent.toFile(), name)
        require(!Files.isSymbolicLink(from)) { "Cannot rename a symbolic link" }
        require(!Files.exists(to, NOFOLLOW_LINKS)) { "Name already exists" }
        return Files.move(from, to).toFile()
    }

    fun paste(file: File, parent: File, move: Boolean): File {
        val from = source(file)
        val to = child(parent, file.name)
        require(!to.startsWith(from)) { "Cannot paste into itself" }
        if (move) {
            Files.walkFileTree(from, object : SimpleFileVisitor<Path>() {
                override fun visitFile(path: Path, attrs: BasicFileAttributes): FileVisitResult {
                    require(attrs.isRegularFile) { "Cannot move links or special files: $path" }
                    return FileVisitResult.CONTINUE
                }
            })
            try {
                return Files.move(from, to).toFile()
            } catch (error: IOException) {
                // Moving a nonempty directory across filesystems can require a copy.
                if (!Files.isDirectory(from, NOFOLLOW_LINKS) || Files.exists(to, NOFOLLOW_LINKS)) throw error
            }
        }
        val created = ArrayList<Path>()
        val buffer = ByteArray(128 * 1024)
        try {
            Files.walkFileTree(from, object : SimpleFileVisitor<Path>() {
                override fun preVisitDirectory(dir: Path, attrs: BasicFileAttributes): FileVisitResult {
                    val dest = to.resolve(from.relativize(dir))
                    created.add(Files.createDirectory(dest))
                    return FileVisitResult.CONTINUE
                }

                override fun visitFile(path: Path, attrs: BasicFileAttributes): FileVisitResult {
                    require(attrs.isRegularFile) { "Cannot copy links or special files: $path" }
                    val dest = to.resolve(from.relativize(path))
                    Files.newInputStream(path, NOFOLLOW_LINKS).use { input ->
                        Files.newOutputStream(dest, CREATE_NEW).use { output ->
                            created.add(dest)
                            while (true) {
                                val n = input.read(buffer)
                                if (n < 0) break
                                output.write(buffer, 0, n)
                            }
                        }
                    }
                    dest.toFile().setLastModified(attrs.lastModifiedTime().toMillis())
                    return FileVisitResult.CONTINUE
                }
            })
        } catch (error: Throwable) {
            created.asReversed().forEach { runCatching { Files.deleteIfExists(it) } }
            throw error
        }
        // Only remove copied entries. Files added during a move must survive.
        if (move) created.asReversed().forEach { Files.delete(from.resolve(to.relativize(it))) }
        return to.toFile()
    }

    fun delete(file: File) {
        Files.walkFileTree(source(file), object : SimpleFileVisitor<Path>() {
            override fun visitFile(path: Path, attrs: BasicFileAttributes): FileVisitResult {
                Files.delete(path)
                return FileVisitResult.CONTINUE
            }

            override fun postVisitDirectory(dir: Path, error: IOException?): FileVisitResult {
                if (error != null) throw error
                Files.delete(dir)
                return FileVisitResult.CONTINUE
            }
        })
    }
}
