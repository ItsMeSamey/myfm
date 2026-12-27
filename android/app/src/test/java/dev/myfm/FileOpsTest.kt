package dev.myfm

import java.io.File
import java.nio.file.FileAlreadyExistsException
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class FileOpsTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun createRenameCopyMoveDelete() {
        val folder = FileOps.create(tmp.root, "source", true)
        FileOps.create(folder, "empty", true)
        val file = FileOps.create(folder, "first", false)
        file.writeText("content")
        file.setLastModified(1600000000000L)
        FileOps.rename(file, "next")
        assertFalse(file.exists())
        val copy = FileOps.paste(folder, tmp.newFolder("dest"), false)
        val moved = FileOps.paste(copy, tmp.newFolder("other"), true)
        assertFalse(copy.exists())
        assertEquals(1600000000000L, moved.resolve("next").lastModified())
        assertTrue(moved.resolve("empty").isDirectory)
        assertEquals("content", moved.resolve("next").readText())
        FileOps.delete(moved)
        assertFalse(moved.exists())
        assertTrue(folder.resolve("next").exists())
    }

    @Test fun noOverwriteOrNestedPaste() {
        val file = tmp.newFile("a")
        val dir = tmp.newFolder("dir")
        val other = dir.resolve("a").apply { writeText("keep") }
        assertThrows(FileAlreadyExistsException::class.java) { FileOps.create(dir, "a", false) }
        assertThrows(IllegalArgumentException::class.java) { FileOps.rename(file, "dir") }
        assertThrows(FileAlreadyExistsException::class.java) { FileOps.paste(file, dir, true) }
        assertThrows(FileAlreadyExistsException::class.java) { FileOps.paste(file, dir, false) }
        assertEquals("keep", other.readText())
        assertTrue(file.exists())
        val sub = dir.resolve("sub").apply { mkdir() }
        assertThrows(IllegalArgumentException::class.java) { FileOps.paste(dir, sub, false) }
        assertFalse(sub.resolve("dir").exists())
    }

    @Test fun unsafeNamesAndRoots() {
        for (name in listOf("", ".", "..", "/tmp", "a/b", "../outside", "\u0000")) {
            assertThrows(IllegalArgumentException::class.java) { FileOps.create(tmp.root, name, true) }
        }
        assertThrows(IllegalArgumentException::class.java) { FileOps.delete(File("/")) }
        assertThrows(IllegalArgumentException::class.java) { FileOps.delete(tmp.root.resolve(".")) }
    }

    @Test fun linksAreNeverFollowed() {
        val src = tmp.newFolder("src")
        val dest = tmp.newFolder("dest")
        val external = tmp.newFile("keep")
        src.resolve("a").writeText("text")
        Files.createSymbolicLink(src.resolve("link").toPath(), tmp.root.toPath())
        assertThrows(IllegalArgumentException::class.java) { FileOps.paste(src, dest, true) }
        assertThrows(IllegalArgumentException::class.java) { FileOps.paste(src, dest, false) }
        assertThrows(IllegalArgumentException::class.java) {
            FileOps.create(src.resolve("link/dest"), "unexpected", false)
        }
        assertFalse(dest.resolve("src").exists())
        assertTrue(src.resolve("a").exists())
        FileOps.delete(src)
        assertTrue(external.exists())
    }
}
