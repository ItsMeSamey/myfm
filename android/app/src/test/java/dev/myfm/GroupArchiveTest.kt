package dev.myfm
import org.junit.Assert.*
import org.junit.Test
import java.nio.file.Files
import java.util.zip.ZipFile
class GroupArchiveTest {
    /** Host-only actual NIO writer; physical Android fixture separately tests Os FD ownership. */
    private fun hostOutput(file: java.io.File): Archives.GroupOutput {
        val channel=java.nio.channels.FileChannel.open(file.toPath(),java.nio.file.StandardOpenOption.CREATE_NEW,java.nio.file.StandardOpenOption.WRITE)
        val owner=requireNotNull(LocalFileReceipt.read(file)).key
        return object:Archives.GroupOutput {
            override val channel=channel
            override fun verifyNamed(){check(owner==LocalFileReceipt.read(file)?.key&&channel.size()==file.length()){ "Archive output name changed" }}
            override fun close()=channel.close()
        }
    }
    @Test fun wholeSelectionOneZipNoOverwriteAndExactRoundtrip() {
        val root=Files.createTempDirectory("myfm-owned-group-archive").toFile().canonicalFile
        try {
            val a=root.resolve("alpha.txt").apply{writeText("alpha")}
            val folder=root.resolve("Folder").apply{mkdir()};folder.resolve("beta.txt").writeText("beta")
            val archive=root.resolve("other.zip").apply{writeBytes(byteArrayOf(1,2,3,4))}
            val conflict=root.resolve("Archive.zip").apply{writeText("unrelated")}
            val selected=listOf(a,folder,archive);val displayed=selected.map{requireNotNull(LocalFileReceipt.read(it))}
            val result=Archives.compressGroup(selected,"zip",displayed,::hostOutput)
            assertEquals("Archive (1).zip",result.name);assertEquals("unrelated",conflict.readText())
            ZipFile(result).use { zip ->
                assertEquals(setOf("alpha.txt","Folder/","Folder/beta.txt","other.zip"),zip.entries().asSequence().map{it.name}.toSet())
                assertEquals("alpha",zip.getInputStream(zip.getEntry("alpha.txt")).reader().readText())
                assertEquals("beta",zip.getInputStream(zip.getEntry("Folder/beta.txt")).reader().readText())
                assertArrayEquals(archive.readBytes(),zip.getInputStream(zip.getEntry("other.zip")).readBytes())
            }
            a.renameTo(root.resolve("old"));a.writeText("replacement")
            assertTrue(runCatching{Archives.compressGroup(selected,"zip",displayed,::hostOutput)}.isFailure)
            assertFalse(root.resolve("Archive (2).zip").exists());assertEquals("replacement",a.readText())
        } finally {root.deleteRecursively()}
    }
    @Test fun outputReplacementIsNeverDeletedOrReportedAsSuccess() {
        val root=Files.createTempDirectory("myfm-owned-output-replaced").toFile().canonicalFile
        try {
            val a=root.resolve("alpha.txt").apply{writeText("alpha")};val b=root.resolve("beta.txt").apply{writeText("beta")}
            val error=runCatching { Archives.compressGroup(listOf(a,b),"zip",listOf(requireNotNull(LocalFileReceipt.read(a)),requireNotNull(LocalFileReceipt.read(b)))) { file ->
                val owned=hostOutput(file)
                object:Archives.GroupOutput {
                    override val channel=owned.channel
                    override fun verifyNamed() { assertTrue(file.renameTo(root.resolve("retained-original.zip")));file.writeText("foreign replacement");owned.verifyNamed() }
                    override fun close()=owned.close()
                }
            }}.exceptionOrNull()
            assertNotNull(error);assertEquals("foreign replacement",root.resolve("Archive.zip").readText());assertTrue(root.resolve("retained-original.zip").isFile);assertEquals("alpha",a.readText());assertEquals("beta",b.readText())
        }finally{root.deleteRecursively()}
    }

    @Test fun queuedCompressionRejectsReplacedReceiptBeforeCreatingOutput() {
        val root = Files.createTempDirectory("myfm-queued-group").toFile().canonicalFile
        try {
            val first = root.resolve("alpha.txt").apply { writeText("alpha") }
            val second = root.resolve("zeta.txt").apply { writeText("zeta") }
            val files = listOf(first,second)
            val displayed = files.map { requireNotNull(LocalFileReceipt.read(it)) }
            val queue = FileOperationQueue()
            val active = queue.enqueue("Earlier",{})
            assertSame(active,queue.startNext())
            val work = queue.enqueue("Compress 2 items",{
                Archives.compressGroup(files,"zip",displayed,::hostOutput)
            })
            assertNull(queue.startNext())
            val retained = root.resolve("retained")
            assertTrue(second.renameTo(retained))
            second.writeText("replacement")
            queue.finish(active)
            assertSame(work,queue.startNext())
            val failure = assertThrows(IllegalStateException::class.java) { work.run() }
            queue.finish(work,failure.message)
            val record = queue.records().first()
            assertEquals(FileOperationQueue.State.FAILED,record.state)
            assertTrue(record.error.orEmpty().contains(second.path))
            assertFalse(root.resolve("Archive.zip").exists())
            assertEquals("zeta",retained.readText())
            assertEquals("replacement",second.readText())
            assertEquals("alpha",first.readText())
        } finally { root.deleteRecursively() }
    }
}
