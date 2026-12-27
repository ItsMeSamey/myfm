package dev.myfm

import java.nio.file.Files
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class ArchivesTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun archivePathsStayInsideOutput() {
        val root = tmp.newFolder("out").canonicalFile
        Files.createSymbolicLink(root.resolve("link").toPath(), tmp.root.toPath())
        for (name in listOf("../escaped", "a/../../bad", "/tmp/test", "..\\escaped", "C:\\bad", "link/file")) {
            assertThrows(IllegalArgumentException::class.java) { Archives.target(root, name) }
        }
        assertEquals(root.resolve("a/b"), Archives.target(root, "./a/b"))
    }

    @Test fun zipPreservesFoldersAndAvoidsOverwrite() {
        val dir = tmp.newFolder("docs")
        dir.resolve("empty").mkdir()
        dir.resolve("hello").writeText("test")
        val existing = tmp.newFile("docs.zip")
        val file = Archives.zip(dir)
        assertEquals("docs (1).zip", file.name)
        assertEquals(0L, existing.length())
        ZipFile(file).use {
            assertTrue(it.getEntry("docs/empty/").isDirectory)
            assertEquals("test", it.getInputStream(it.getEntry("docs/hello")).reader().readText())
        }
    }

    @Test fun zipRejectsLinksAndRemovesPartialFile() {
        val dir = tmp.newFolder("docs")
        Files.createSymbolicLink(dir.resolve("link").toPath(), tmp.root.toPath())
        assertThrows(IllegalArgumentException::class.java) { Archives.zip(dir) }
        assertFalse(tmp.root.resolve("docs.zip").exists())
    }

    @Test fun selectDeviceSplits() {
        val names = listOf("splits/base-master.apk", "splits/base-arm64_v8a.apk", "splits/base-en.apk",
            "splits/base-x86.apk", "standalones/standalone.apk", "manifest.json")
        val entries = names.map(::ZipEntry)
        assertEquals(entries.take(3), selectApks(entries, listOf("arm64-v8a", "x86")))
        assertThrows(IllegalStateException::class.java) { selectApks(entries, listOf("armeabi")) }
        val universal = ZipEntry("universal.apk")
        assertEquals(listOf(universal), selectApks(entries + universal, emptyList()))
    }
}
