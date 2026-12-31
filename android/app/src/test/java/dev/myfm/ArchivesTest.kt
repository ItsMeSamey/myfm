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

    @Test fun archiveIndexRejectsAliasesAndEscapes() {
        val index = ArchiveIndex()
        index.add(archivePath("./a//b/c"), false, 42, 1000)
        index.add(archivePath("a/"), true, 0, 99)
        assertEquals("a", index.list("").single().file.path)
        assertTrue(index.list("a").single().directory)
        assertEquals(42L, index.list("a/b").single().size)
        assertEquals(1,index.list("").single().directItems)
        assertEquals(1,index.list("a").single().directItems)
        assertNull(index.list("a/b").single().directItems)
        assertThrows(IllegalArgumentException::class.java) { index.add("a/b",false,0,0) }
        assertThrows(IllegalArgumentException::class.java) { index.add("a/b/c/d",false,0,0) }
        assertThrows(IllegalArgumentException::class.java) { index.add("a/b/c",false,0,0) }
        for (path in listOf("/root", "./C:/file", "a/../b", "..\\escape", "bad\u0000", "a/".repeat(129)))
            assertThrows(IllegalArgumentException::class.java) { archivePath(path) }
    }

    @Test fun interleavedHeadersPreserveOrderAndImmediateCounts() {
        val index = ArchiveIndex()
        index.add("z/first",false,1,1)
        index.add("a",true,0,2)
        index.add("z/nested/file",false,2,3)
        index.add("top",false,3,4)
        index.add("z",true,0,5)
        index.add("z/last",false,4,6)
        val root = index.list("")
        assertEquals(listOf("z","a","top"),root.map { it.file.path })
        assertEquals(listOf(3,0,null),root.map { it.directItems })
        assertEquals(5L,root.first().modified)
        assertTrue(index.list("a").isEmpty())
        assertEquals(listOf("first","nested","last"),index.list("z").map { it.file.name })
        assertEquals(1,index.list("z")[1].directItems)
        assertThrows(IllegalArgumentException::class.java) { index.list("top") }
        assertThrows(IllegalStateException::class.java) { index.list("missing") }
    }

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
    @Test fun checkedExtractionFailureRetainsOwnedAndForeignDirectories() {
        val parent=tmp.newFolder("owned-extract").canonicalFile
        val source=parent.resolve("item.zip").apply{writeText("owned")}
        val existing=parent.resolve("item").apply{check(mkdir());resolve("foreign").writeText("existing")}
        val held=parent.resolve("held-original")
        val error=assertThrows(java.io.IOException::class.java) {
            Archives.extractionFolder(source,{assertEquals("owned",source.readText())}) { destination ->
                assertEquals("item (1)",destination.root.name)
                destination.directory(destination.root.resolve("nested"))
                destination.root.resolve("nested/partial").writeText("preserve")
                Files.move(destination.root.toPath(),held.toPath())
                check(destination.root.mkdir());destination.root.resolve("foreign").writeText("replacement")
                destination.directory(destination.root.resolve("new"))
            }
        }
        assertTrue(error.message!!.contains("Extraction incomplete"))
        assertEquals("existing",existing.resolve("foreign").readText())
        assertEquals("preserve",held.resolve("nested/partial").readText())
        assertEquals("replacement",parent.resolve("item (1)/foreign").readText())
        assertFalse(parent.resolve("item (1)/new").exists())
        assertEquals("owned",source.readText())
    }

    @Test fun checkedExtractionDoesNotAdoptUnknownChildOrDeletePartial() {
        val parent=tmp.newFolder("owned-child").canonicalFile
        val source=parent.resolve("test.zip").apply{writeText("input")}
        assertThrows(java.io.IOException::class.java) {
            Archives.extractionFolder(source,{}) { destination ->
                destination.directory(destination.root.resolve("known"))
                destination.root.resolve("known/partial").writeText("partial")
                val unknown=destination.root.resolve("unknown").apply{check(mkdir());resolve("keep").writeText("foreign")}
                destination.directory(unknown)
            }
        }
        assertEquals("partial",parent.resolve("test/known/partial").readText())
        assertEquals("foreign",parent.resolve("test/unknown/keep").readText())
    }

}
