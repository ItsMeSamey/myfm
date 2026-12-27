package dev.myfm

import java.io.*
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class RemoteFilesTest {
    @get:Rule val tmp = TemporaryFolder()

    // Use a distinct opaque reference type to exercise all four endpoint combinations on the JVM.
    private open class Volume : Store<String> {
        override fun info(ref: String): Item<String> {
            val f = LocalStore.info(File(ref))
            return Item(ref, f.id, f.name, f.dir, f.size)
        }
        override fun children(dir: String) = File(dir).listFiles()!!.map { info(it.path) }
        override fun create(dir: String, source: Item<*>) = info(FileOps.create(File(dir), source.name, source.dir).path)
        override fun read(ref: String) = File(ref).inputStream() as InputStream
        override fun write(ref: String) = File(ref).outputStream() as OutputStream
        override fun remove(ref: String) = Files.delete(File(ref).toPath())
    }

    @Test fun localToRemoteToRemoteToLocal() {
        val a = tmp.newFolder("source")
        val bytes = ByteArray(2 * 256 * 1024 + 15) { it.toByte() }
        a.resolve("file").writeBytes(bytes)
        a.resolve("empty").mkdir()
        val remote = Volume()
        val b = transfer(LocalStore,a,remote,tmp.newFolder("phone").path,false)
        val c = transfer(remote,b,remote,tmp.newFolder("desktop").path,true)
        val d = transfer(remote,c,LocalStore,tmp.newFolder("receive"),true)
        assertTrue(a.exists())
        assertFalse(File(b).exists())
        assertFalse(File(c).exists())
        assertArrayEquals(bytes,d.resolve("file").readBytes())
        assertTrue(d.resolve("empty").isDirectory)
    }

    @Test fun rejectOverwriteDescendantsAndLinks() {
        val a = tmp.newFolder("a")
        val b = tmp.newFolder("b")
        val child = a.resolve("inside").apply { mkdir() }
        val conflict = b.resolve("a").apply { writeText("keep") }
        val remote = Volume()
        assertThrows(IllegalArgumentException::class.java) { transfer(LocalStore,a,remote,b.path,true) }
        assertThrows(IllegalArgumentException::class.java) { transfer(remote,a.path,remote,child.path,false) }
        Files.createSymbolicLink(a.resolve("link").toPath(), b.toPath())
        assertThrows(IllegalArgumentException::class.java) { transfer(LocalStore,a,remote,b.path,true) }
        assertEquals("keep",conflict.readText())
        assertTrue(a.exists())
    }

    @Test fun corruptReadbackRollsBackCreatedTreeOnly() {
        val a = tmp.newFolder("a")
        a.resolve("data").writeText("original")
        val b = tmp.newFolder("b")
        b.resolve("other").writeText("untouched")
        val corrupt = object : Volume() {
            override fun read(ref: String) = "modified".byteInputStream()
        }
        assertThrows(IllegalStateException::class.java) { transfer(LocalStore,a,corrupt,b.path,true) }
        assertFalse(b.resolve("a").exists())
        assertEquals("untouched",b.resolve("other").readText())
        assertEquals("original",a.resolve("data").readText())
    }

    @Test fun keepBothWhenSourceChangesBeforeDelete() {
        val a = tmp.newFile("data").apply { writeText("original") }
        val b = tmp.newFolder("b")
        val changing = object : Volume() {
            override fun read(ref: String): InputStream {
                a.writeText("modified")
                return super.read(ref)
            }
        }
        assertThrows(IOException::class.java) { transfer(LocalStore,a,changing,b.path,true) }
        assertEquals("modified",a.readText())
        assertEquals("original",b.resolve("data").readText())
    }

    @Test fun revokeBeforeSourceDeletion() {
        val a = tmp.newFile("data").apply { writeText("content") }
        val b = tmp.newFolder("b")
        var reads = 0
        var revoked = false
        val source = object : Volume() {
            override fun read(ref: String): InputStream {
                if (++reads == 2) return object : FilterInputStream(super.read(ref)) {
                    override fun close() { super.close(); revoked = true }
                }
                return super.read(ref)
            }
        }
        assertThrows(IOException::class.java) {
            transfer(source,a.path,LocalStore,b,true) { if (revoked) throw SecurityException("Revoked") }
        }
        assertEquals("content",a.readText())
        assertEquals("content",b.resolve("data").readText())
    }

    @Test fun exportOnlyToAnEmptyDocument() {
        val a = tmp.newFile("original").apply { writeText("source") }
        val b = tmp.newFile("renamed").apply { writeText("keep") }
        val remote = Volume()
        assertThrows(IllegalArgumentException::class.java) { transfer(LocalStore,a,remote,b.path,true,true) }
        assertEquals("keep",b.readText())
        b.writeText("")
        transfer(LocalStore,a,remote,b.path,true,true)
        assertFalse(a.exists())
        assertEquals("source",b.readText())
    }
}
