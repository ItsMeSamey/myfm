package dev.myfm

import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class MyFmProviderTest {
    @get:Rule val tmp = TemporaryFolder()

    @Test fun relativePathsOnly() {
        assertEquals(emptyList<String>(),relativeParts(""))
        assertEquals(listOf("one","two.txt"),relativeParts("one/two.txt"))
        for (s in listOf("/",".","..","../other","a//b","a/./b","a/../b","a/","a\\b","a\u0000b",
            "/sdcard/Download", "content://host/file", "a\nb","x".repeat(256)))
            assertThrows(IllegalArgumentException::class.java) { relativeParts(s) }
    }

    @Test fun confinedToDownloads() {
        val root = tmp.newFolder("Download")
        val file = root.resolve("folder").apply { mkdir() }.resolve("one").apply { writeText("one") }
        assertEquals(file,downloadChild(root,"folder/one"))
        assertEquals(root,downloadChild(root,""))
        val other = tmp.newFolder("private")
        other.resolve("two").writeText("two")
        Files.createSymbolicLink(root.resolve("link").toPath(),other.toPath())
        assertThrows(IllegalArgumentException::class.java) { downloadChild(root,"link/two") }
        assertThrows(IllegalArgumentException::class.java) { downloadChild(root,"../private/two") }
        assertThrows(IllegalArgumentException::class.java) { downloadChild(root.resolve("link"),"two") }
    }

    @Test fun copyRetainsSourceAndMoveDeletesOnlyVerifiedSource() {
        val source = tmp.newFile("payload").apply { writeText("verified payload") }
        val copy = tmp.newFolder("copy")
        val move = tmp.newFolder("move")
        transfer(LocalStore,source,LocalStore,copy,false) {}
        assertEquals("verified payload",source.readText())
        assertEquals("verified payload",copy.resolve("payload").readText())
        transfer(LocalStore,source,LocalStore,move,true) {}
        assertFalse(source.exists())
        assertEquals("verified payload",move.resolve("payload").readText())
        assertEquals("verified payload",copy.resolve("payload").readText())
    }

    @Test fun revokeBetweenBlocksStopsAccessAndLeavesSource() {
        val source = tmp.newFile("large").apply { writeBytes(ByteArray(700000)) }
        val root = tmp.newFolder("Download")
        val partial = root.resolve("large")
        val error = assertThrows(java.io.IOException::class.java) {
            transfer(LocalStore,source,LocalStore,root,true) {
                if (partial.length() > 0) throw SecurityException("Revoked")
            }
        }
        assertTrue(error.message!!.contains("partial"))
        assertEquals(256L * 1024,partial.length())
        assertEquals(700000L,source.length())
    }

    @Test fun newlyAddedDownloadIsNotDeletedDuringMove() {
        val source = tmp.newFolder("Download","source")
        val target = tmp.newFolder("mounted")
        source.resolve("first").writeText("first")
        val later = source.resolve("later")
        assertThrows(java.io.IOException::class.java) {
            transfer(LocalStore,source,LocalStore,target,true) {
                if (target.resolve("source").exists() && !later.exists()) later.writeText("keep")
            }
        }
        assertEquals("first",target.resolve("source/first").readText())
        assertEquals("keep",later.readText())
    }
}
