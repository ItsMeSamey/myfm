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

    private open class DigestVolume : Volume() {
        var reads=0;var writes=0;var digests=0;var removes=0
        override fun read(ref: String): InputStream { reads++;return super.read(ref) }
        override fun write(ref: String): OutputStream { writes++;return super.write(ref) }
        override fun remove(ref:String) { removes++;super.remove(ref) }
        override fun digest(item:Item<String>,expectedSize:Long):ByteArray? {
            digests++
            val md=java.security.MessageDigest.getInstance("SHA-256")
            var total=0L
            super.read(item.ref).use { input ->
                val buffer=ByteArray(64*1024)
                while(true) {
                    val n=input.read(buffer);if(n<0)break
                    total+=n;md.update(buffer,0,n)
                }
            }
            assertEquals(expectedSize,total)
            return md.digest()
        }
    }

    @Test fun digestVerificationAvoidsRemoteReadbackWithoutDuplicateWrites() {
        val source=tmp.newFile("owned").apply { writeBytes(ByteArray(512*1024+7){it.toByte()}) }
        val remote=DigestVolume()
        val dest=File(transfer(LocalStore,source,remote,tmp.newFolder("target").path,false))
        assertEquals(1,remote.writes);assertEquals(1,remote.digests);assertEquals(0,remote.reads)
        assertArrayEquals(source.readBytes(),dest.readBytes())
    }

    @Test fun unsupportedDigestFallsBackToOrdinaryReadBeforeAnyAttempt() {
        val source=tmp.newFile("owned").apply { writeText("actual bytes") }
        val remote=object:DigestVolume() {
            override fun digest(item:Item<String>,expectedSize:Long):ByteArray? = null
        }
        val dest=File(transfer(LocalStore,source,remote,tmp.newFolder("target").path,false))
        assertEquals(1,remote.writes);assertEquals(0,remote.digests);assertEquals(1,remote.reads)
        assertArrayEquals(source.readBytes(),dest.readBytes())
    }

    @Test fun failedOrIncorrectDigestNeverReadsAgainOrDeletesSource() {
        for (unknown in listOf(false,true)) {
            val source=tmp.newFile("owned-$unknown").apply { writeText("actual bytes") }
            val target=tmp.newFolder("target-$unknown")
            val remote=object:DigestVolume() {
                override fun digest(item:Item<String>,expectedSize:Long):ByteArray {
                    digests++
                    if (unknown) throw IOException("Original digest outcome unknown")
                    return ByteArray(32)
                }
            }
            assertTrue(runCatching { transfer(LocalStore,source,remote,target.path,true) }.isFailure)
            assertEquals(1,remote.writes);assertEquals(1,remote.digests);assertEquals(0,remote.reads)
            assertEquals("actual bytes",source.readText())
            assertFalse(target.resolve(source.name).exists())
        }
    }

    @Test fun remoteMoveRechecksDigestBeforeDeletingExactSource() {
        for (changed in listOf(false,true)) {
            val source=tmp.newFile("owned-$changed").apply { writeText("actual bytes") }
            val target=tmp.newFolder("receive-$changed")
            val remote=object:DigestVolume() {
                override fun digest(item:Item<String>,expectedSize:Long):ByteArray? {
                    val original=super.digest(item,expectedSize)
                    return if(changed)ByteArray(32) else original
                }
            }
            val result=runCatching { transfer(remote,source.path,LocalStore,target,true) }
            assertEquals(!changed,result.isSuccess)
            assertEquals(1,remote.reads);assertEquals(1,remote.digests)
            assertEquals(if(changed)0 else 1,remote.removes)
            assertEquals(changed,source.exists())
            assertEquals("actual bytes",target.resolve(source.name).readText())
        }
    }

    // A generated immutable 100MiB byte stream, independent server-side
    // verification, and explicit simulated wire counts. No disk or giant buffer.
    private class VirtualVolume(private val label:String,source:Boolean,
                                private val supportsDigest:Boolean):Store<String> {
        companion object { const val FILE_SIZE=100L*1024*1024 }
        private var present=source
        private var size=if(source)FILE_SIZE else 0L
        var wireRead=0L;var wireWrite=0L;var wireDigest=0L;var digestCalls=0
        var writes=0
        override fun info(ref:String):Item<String> {
            if(ref=="root")return Item(ref,"$label/root","root",true,-1)
            check(ref=="file" && present)
            return Item(ref,"$label/file","file",false,size)
        }
        override fun children(dir:String)=if(present)listOf(info("file")) else emptyList()
        override fun create(dir:String,source:Item<*>):Item<String> {
            check(dir=="root" && source.name=="file" && !present)
            present=true;size=0;return info("file")
        }
        private fun generated(countWire:Boolean):InputStream=object:InputStream() {
            var left=size
            override fun read():Int {
                if(left==0L)return -1
                left--;if(countWire)wireRead++;return 0x5a
            }
            override fun read(b:ByteArray,off:Int,len:Int):Int {
                if(left==0L)return -1
                val count=minOf(left,len.toLong()).toInt()
                b.fill(0x5a,off,off+count);left-=count
                if(countWire)wireRead+=count
                return count
            }
        }
        override fun read(ref:String):InputStream { info(ref);return generated(true) }
        override fun write(ref:String):OutputStream {
            info(ref);writes++
            return object:OutputStream() {
                override fun write(b:Int) { check(b==0x5a);size++;wireWrite++ }
                override fun write(b:ByteArray,off:Int,len:Int) {
                    for(i in off until off+len)check(b[i]==0x5a.toByte())
                    size+=len;wireWrite+=len
                }
            }
        }
        override fun digest(item:Item<String>,expectedSize:Long):ByteArray? {
            if(!supportsDigest)return null
            check(info(item.ref)==item && size==expectedSize)
            digestCalls++
            val md=java.security.MessageDigest.getInstance("SHA-256")
            generated(false).use { input ->
                val buffer=ByteArray(64*1024)
                while(true){val n=input.read(buffer);if(n<0)break;md.update(buffer,0,n)}
            }
            wireDigest+=64 // canonical lowercase SHA-256 hex response body only
            return md.digest()
        }
        override fun remove(ref:String) { info(ref);present=false }
    }

    @Test fun synthetic100MiBExactWireTrafficComparedToLegacyVerification() {
        val n=VirtualVolume.FILE_SIZE
        for (digest in listOf(false,true)) {
            val source=VirtualVolume("source",true,false)
            val dest=VirtualVolume("dest",false,digest)
            assertEquals("file",transfer(source,"file",dest,"root",false))
            assertEquals(n,source.wireRead);assertEquals(n,dest.wireWrite);assertEquals(1,dest.writes)
            assertEquals(n,dest.info("file").size)
            assertEquals(if(digest)0L else n,dest.wireRead)
            assertEquals(if(digest)64L else 0L,dest.wireDigest)
            assertEquals(if(digest)1 else 0,dest.digestCalls)
        }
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
