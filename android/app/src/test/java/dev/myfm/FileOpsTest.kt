package dev.myfm

import java.io.File
import java.io.IOException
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

    @Test fun forcedDirectoryMoveVerifiesCopyAndPreservesTimestamp() {
        val source = tmp.newFolder("source")
        val data = source.resolve("data").apply { writeText("original") }
        assertTrue(data.setLastModified(1600000000000L))
        source.resolve("empty").mkdir()
        val parent = tmp.newFolder("destination")
        val moved = FileOps.paste(source, parent, true, { _, _ -> throw IOException("EXDEV") })
        assertFalse(source.exists())
        assertEquals("original", moved.resolve("data").readText())
        assertEquals(1600000000000L, moved.resolve("data").lastModified())
        assertTrue(moved.resolve("empty").isDirectory)
    }

    @Test fun forcedDirectoryMoveKeepsChangedSourceAndVerifiedDestination() {
        val source = tmp.newFolder("source")
        val data = source.resolve("data").apply { writeText("original") }
        val timestamp = data.lastModified()
        val parent = tmp.newFolder("destination")
        val dest = parent.resolve("source/data")
        var changed = false
        assertThrows(IOException::class.java) {
            FileOps.paste(source, parent, true, { _, _ -> throw IOException("EXDEV") }) {
                if (!changed && dest.length() == 8L) {
                    changed = true
                    data.writeText("modified")
                    assertTrue(data.setLastModified(timestamp))
                }
            }
        }
        assertTrue(changed)
        assertEquals("modified", data.readText())
        assertEquals("original", dest.readText())
    }

    @Test fun forcedDirectoryMoveRejectsCorruptDestinationWithoutRemovingSource() {
        val source = tmp.newFolder("source")
        val data = source.resolve("data").apply { writeText("original") }
        val parent = tmp.newFolder("destination")
        val dest = parent.resolve("source/data")
        var changed = false
        assertThrows(IllegalStateException::class.java) {
            FileOps.paste(source, parent, true, { _, _ -> throw IOException("EXDEV") }) {
                if (!changed && dest.length() == 8L) {
                    changed = true
                    dest.writeText("modified")
                }
            }
        }
        assertTrue(changed)
        assertEquals("original", data.readText())
        assertFalse(parent.resolve("source").exists())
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

    @Test fun sameFolderCopiesMatchDesktopNamesAndKeepExistingEntries() {
        val file = tmp.newFile("report.final.txt").apply { writeText("original") }
        val first = FileOps.paste(file, tmp.root, false)
        assertEquals("report.final (copy).txt", first.name)
        assertEquals("report.final (copy 2).txt", FileOps.paste(first, tmp.root, false).name)
        assertEquals("report.final (copy 3).txt", FileOps.paste(file, tmp.root, false).name)
        assertEquals("original", file.readText())
        assertEquals("original", first.readText())
        assertThrows(IllegalArgumentException::class.java) { FileOps.paste(file, tmp.root, true) }

        val archive = tmp.newFile("data.TAR.GZ").apply { writeText("archive") }
        assertEquals("data (copy).TAR.GZ", FileOps.paste(archive, tmp.root, false).name)
        val dotfile = tmp.newFile(".hidden").apply { writeText("hidden") }
        assertEquals(".hidden (copy)", FileOps.paste(dotfile, tmp.root, false).name)
        val dir = tmp.newFolder("project.v1")
        dir.resolve("nested").apply { mkdir() }.resolve("file").writeText("nested")
        val copied = FileOps.paste(dir, tmp.root, false)
        assertEquals("project.v1 (copy)", copied.name)
        assertEquals("nested", copied.resolve("nested/file").readText())
        assertThrows(IllegalArgumentException::class.java) { FileOps.paste(dir, dir, false) }
    }

    @Test fun sameFolderCopyDoesNotSplitUtf8OrCompoundExtension() {
        val stem = "é".repeat(118) + "🙂".repeat(2)
        val file = tmp.newFile(stem + ".tar.gz").apply { writeText("long") }
        val result = FileOps.paste(file, tmp.root, false)
        assertTrue(result.name.endsWith(" (copy).tar.gz"))
        assertTrue(result.name.toByteArray(Charsets.UTF_8).size <= 255)
        assertFalse(result.name.contains('\ufffd'))
        assertEquals("long", result.readText())
        assertEquals("long", file.readText())
        // Direct boundary test forces trimming a supplementary scalar, not half of it.
        val narrow = LocalCopyName("A🙂.txt", false, 14).candidate(1)
        assertEquals("A (copy).txt", narrow)
        assertEquals("line\nname (copy 3).txt", LocalCopyName("line\nname (copy 2).txt", false).candidate(3))
    }

    @Test fun localCopiesAndForcedMovesKeepNewlinesAndBackslashes() {
        val file = tmp.newFile("line\nname.txt").apply { writeText("line") }
        val copied = FileOps.paste(file, tmp.root, false)
        assertEquals("line\nname (copy).txt", copied.name)
        assertEquals("line", copied.readText())
        assertEquals("line", file.readText())

        val source = tmp.newFolder("directory")
        source.resolve("child\\name\n.txt").writeText("nested")
        val target = tmp.newFolder("target")
        val moved = FileOps.paste(source, target, true, { _, _ -> throw IOException("EXDEV") })
        assertEquals("nested", moved.resolve("child\\name\n.txt").readText())
        assertFalse(source.exists())
    }

    @Test fun sameFolderCopyReservesNameAtomicallyAndDoesNotOverwriteRaceWinner() {
        val file = tmp.newFile("race.txt").apply { writeText("original") }
        var attempted = false
        val contender = object : Store<File> by LocalStore {
            override fun create(dir: File, source: Item<*>): Item<File> {
                if (!attempted) {
                    attempted = true
                    assertEquals("race (copy).txt", source.name)
                    FileOps.create(dir, source.name, false).writeText("independent")
                }
                return LocalStore.create(dir, source)
            }
        }
        val copied = transfer(LocalStore, file, contender, tmp.root, false)
        assertTrue(attempted)
        assertEquals("race (copy 2).txt", copied.name)
        assertEquals("independent", tmp.root.resolve("race (copy).txt").readText())
        assertEquals("original", copied.readText())
        assertEquals("original", file.readText())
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
