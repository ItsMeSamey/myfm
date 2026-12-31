package dev.myfm

import android.content.pm.ProviderInfo
import android.database.MatrixCursor
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.provider.DocumentsProvider
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowContentResolver
import java.io.File
import java.nio.file.Files
import kotlinx.coroutines.*
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35])
class DocumentTransferTest {
    private val app = RuntimeEnvironment.getApplication()
    private val dir = Files.createTempDirectory(app.cacheDir.toPath(),"peer").toFile()
    private val authority = app.packageName + ".centeral"
    private val account = "a".repeat(64)
    private val owner = com.smallthingz.mysync.client.Identity(account,"d".repeat(64),"e".repeat(64))
    private val namespace = dev.myfm.centeral.linkedTreeId(owner)
    private val desktop = account + "_" + "b".repeat(64)
    private val laptop = account + "_" + "c".repeat(64)
    private val stats = mutableMapOf<String,Int>()
    private val lists = mutableMapOf<String,Int>()
    private val deletes = mutableListOf<String>()
    private var beforeList: (String) -> Unit = {}
    private var beforeStat: (String,Int) -> Unit = { _,_ -> }
    private var reorderColumns=false
    private val provider = object : DocumentsProvider() {
        private val files = mutableMapOf(namespace to dir,desktop to dir.resolve("device").apply { mkdir() },
            laptop to dir.resolve("laptop").apply { mkdir() })
        override fun onCreate() = true
        override fun queryRoots(projection: Array<out String>?) = MatrixCursor(arrayOf("root_id"))
        override fun isChildDocument(parent: String, id: String) = parent == namespace && id in files
        private fun cursor(columns: Array<out String>?, ids: Collection<String>) =
            MatrixCursor(requireNotNull(columns).let { if(reorderColumns) it.reversedArray() else it }).apply {
                assertFalse(columns.any { it in setOf(dev.myfm.centeral.PARTITION,dev.myfm.centeral.TRASH,dev.myfm.centeral.THUMBNAIL_VERSION) })
                for (id in ids) {
                    val file = files.getValue(id)
                    newRow().add(Doc.COLUMN_DOCUMENT_ID,id).add(Doc.COLUMN_DISPLAY_NAME,file.name)
                        .add(Doc.COLUMN_SIZE,file.length()).add(Doc.COLUMN_FLAGS,Doc.FLAG_SUPPORTS_DELETE)
                        .add(Doc.COLUMN_MIME_TYPE,if (file.isDirectory) Doc.MIME_TYPE_DIR else "application/octet-stream")
                }
            }
        override fun queryDocument(id: String, projection: Array<out String>?): MatrixCursor {
            val count = (stats[id] ?: 0) + 1
            stats[id] = count
            beforeStat(id,count)
            return cursor(projection,listOf(id))
        }
        override fun queryChildDocuments(parent: String, projection: Array<out String>?, sort: String?): MatrixCursor {
            lists[parent] = (lists[parent] ?: 0) + 1
            beforeList(parent)
            return cursor(projection,files.filterValues { it.parentFile == files.getValue(parent) }.keys)
        }
        override fun createDocument(parent: String, type: String, name: String): String {
            val id = java.util.UUID.randomUUID().toString()
            val file = files.getValue(parent).resolve(name)
            check(if (type == Doc.MIME_TYPE_DIR) file.mkdir() else file.createNewFile())
            files[id] = file
            return id
        }
        override fun deleteDocument(id: String) {
            deletes += id
            check(files.getValue(id).delete()); files.remove(id)
        }
        override fun openDocument(id: String, mode: String, signal: CancellationSignal?) =
            ParcelFileDescriptor.open(files.getValue(id),ParcelFileDescriptor.parseMode(mode))
    }

    private fun attachProvider() {
        provider.attachInfo(app, ProviderInfo().apply {
            authority = this@DocumentTransferTest.authority
            exported = true
            grantUriPermissions = true
            readPermission = android.Manifest.permission.MANAGE_DOCUMENTS
            writePermission = readPermission
        })
        ShadowContentResolver.registerProviderInternal(authority,provider)
    }

    @Test fun reorderedProviderProjectionKeepsIdentityTypeAndCapabilities() {
        try {
            attachProvider()
            val remote=RemoteFiles(app.contentResolver)
            val tree=Docs.buildTreeDocumentUri(authority,namespace)
            val root=remote.root(tree)
            val expected=remote.list(root)
            reorderColumns=true
            val actual=remote.list(root)
            assertEquals(expected,actual)
            assertEquals(expected.first(),remote.stat(expected.first().uri))
            assertEquals(2,lists[namespace])
            assertEquals(1,stats[desktop])
        } finally { dir.deleteRecursively() }
    }

    @Test fun moveRoundTrip() {
        try {
            attachProvider()
            val remote = RemoteFiles(app.contentResolver,centeralAuthority="different.centeral")
            val tree = Docs.buildTreeDocumentUri(authority,namespace)
            assertThrows(IllegalArgumentException::class.java) {
                DeviceCatalog(app).all(Docs.buildTreeDocumentUri("other",namespace))
            }
            val devices = DeviceCatalog(app).all(tree)
            assertEquals(listOf("device","laptop"),devices.map { it.current.name })
            val root = devices.first().current.uri
            val source = dir.resolve("photos").apply { mkdir() }
            val bytes = ByteArray(512*1024+47) { it.toByte() }
            source.resolve("sample.bin").writeBytes(bytes)
            remote.paste(source,root,true)
            assertFalse(source.exists())
            val entry = remote.list(root).single()
            assertEquals("photos",entry.name)
            assertArrayEquals(bytes,dir.resolve("device/photos/sample.bin").readBytes())
            val other = devices.last().current.uri
            remote.paste(entry.uri,other,false)
            assertArrayEquals(bytes,dir.resolve("laptop/photos/sample.bin").readBytes())
            assertArrayEquals(bytes,dir.resolve("device/photos/sample.bin").readBytes())
            remote.paste(entry.uri,dir,true)
            assertArrayEquals(bytes,source.resolve("sample.bin").readBytes())
            assertTrue(remote.list(root).isEmpty())
        } finally { dir.deleteRecursively() }
    }

    @Test fun recursiveDeleteChecksOneFreshStatPerNodeAndOriginalEmptyDirectoryFence() {
        try {
            attachProvider()
            val remote = RemoteFiles(app.contentResolver,centeralAuthority="different.centeral")
            val tree = Docs.buildTreeDocumentUri(authority,namespace)
            val parent = Docs.buildDocumentUriUsingTree(tree,desktop)
            val folder = remote.create(parent,"delete-me",true)
            val one = remote.create(folder,"one",false)
            val two = remote.create(folder,"two",false)
            val displayed = remote.stat(folder)
            val folderId = Docs.getDocumentId(folder)
            val oneId = Docs.getDocumentId(one)
            val twoId = Docs.getDocumentId(two)
            stats.clear(); lists.clear(); deletes.clear()
            remote.deleteDisplayed(folder,displayed)
            // Displayed equality + snapshot root + fresh root comparison;
            // each child is listed by the snapshot and checked once immediately
            // before removal. Empty-directory recheck stays independent.
            assertEquals(mapOf(folderId to 3,oneId to 1,twoId to 1),stats)
            assertEquals(mapOf(folderId to 2),lists)
            assertEquals(listOf(twoId,oneId,folderId),deletes)
            assertFalse(dir.resolve("device/delete-me").exists())
            assertTrue(dir.resolve("laptop").isDirectory)
        } finally { dir.deleteRecursively() }
    }

    @Test fun deleteRejectsChangedSnapshotAndRevokedAccessBeforeMutation() {
        try {
            attachProvider()
            val tree = Docs.buildTreeDocumentUri(authority,namespace)
            val parent = Docs.buildDocumentUriUsingTree(tree,desktop)
            var revoke = false
            val remote = RemoteFiles(app.contentResolver,
                checkAccess={ if (revoke) throw SecurityException("Revoked") },
                centeralAuthority="different.centeral")
            for (changed in listOf(true,false)) {
                val name = "retain-$changed"
                val uri = remote.create(parent,name,false)
                val id = Docs.getDocumentId(uri)
                val file = dir.resolve("device/$name").apply { writeText("original") }
                val displayed = remote.stat(uri)
                stats.clear(); lists.clear(); deletes.clear()
                beforeStat = { queried,count ->
                    if (queried == id && count == 3) {
                        if (changed) file.writeText("replacement longer than original")
                        else revoke = true
                    }
                }
                if (changed) assertThrows(IllegalStateException::class.java) {
                    remote.deleteDisplayed(uri,displayed)
                } else assertThrows(SecurityException::class.java) {
                    remote.deleteDisplayed(uri,displayed)
                }
                assertEquals(mapOf(id to 3),stats)
                assertTrue(lists.isEmpty())
                assertTrue(deletes.isEmpty())
                assertEquals(if (changed) "replacement longer than original" else "original",file.readText())
                revoke = false
                beforeStat = { _,_ -> }
            }
        } finally { dir.deleteRecursively() }
    }


    @Test fun linkedPresentationKeepsExactHandlesAndStableTiesAcrossOrders() {
        fun row(name:String,size:Long,id:String,disk:Partition?=null)=RemoteEntry(
            Docs.buildDocumentUri(authority,id),name,disk!=null,size,"text/plain",0,disk)
        val a=row("a",42,"first")
        val same=row("A",42,"second")
        val unknown=row("z",-1,"unknown")
        val hidden=row(".private",Long.MAX_VALUE,"hidden")
        val volume=row(".mounted",-1,"mount",Partition("device","fs",Long.MAX_VALUE-1,true,false))
        val observation=listOf(unknown,hidden,a,volume,same)
        val names=presentLinkedEntries(observation,0,false)
        assertEquals(listOf(volume,a,same,unknown),names)
        val sizes=presentLinkedEntries(observation,1,true)
        assertEquals(listOf(hidden,volume,a,same,unknown),sizes)
        assertEquals(listOf(volume,a,same,unknown),presentLinkedEntries(observation,1,false))
        assertSame(a,names[1])
        assertSame(same,sizes[3])
        assertEquals(listOf(unknown,hidden,a,volume,same),observation)
    }

    @Test fun sameOwnerListingSharesRealProviderReadAcrossSortAndHiddenWhileOwnerAndAgeRemainDistinct() = runBlocking {
        val started=CountDownLatch(1);val finish=CountDownLatch(1)
        val scope=CoroutineScope(SupervisorJob()+Dispatchers.IO)
        var time=0L
        val cache=ListingCache<android.net.Uri,RemoteEntry>(scope){time}
        val tree=Docs.buildTreeDocumentUri(authority,namespace)
        val parent=Docs.buildDocumentUriUsingTree(tree,desktop)
        try {
            attachProvider()
            val remote=RemoteFiles(app.contentResolver,centeralAuthority="different.centeral")
            remote.create(parent,"alpha",false)
            remote.create(parent,"zeta",false)
            remote.create(parent,".hidden",false)
            dir.resolve("device/alpha").writeText("a")
            dir.resolve("device/zeta").writeText("larger")
            dir.resolve("device/.hidden").writeText("largest hidden")
            lists.clear()
            beforeList={ id -> if(id==desktop) {started.countDown();check(finish.await(5,TimeUnit.SECONDS))} }
            suspend fun view(uri:android.net.Uri,sort:Int,hidden:Boolean)=cache.getMapped(uri,{signal->
                RemoteFiles(app.contentResolver,centeralAuthority="different.centeral",queryCancellation=signal).list(uri)
            }){ rows -> presentLinkedEntries(rows,sort,hidden).map { it.name } }
            val name=async(start=CoroutineStart.UNDISPATCHED){view(parent,0,false)}
            assertTrue(started.await(5,TimeUnit.SECONDS))
            val size=async(start=CoroutineStart.UNDISPATCHED){view(parent,1,true)}
            finish.countDown()
            assertEquals(listOf("alpha","zeta"),name.await())
            assertEquals(listOf(".hidden","zeta","alpha"),size.await())
            assertEquals(mapOf(desktop to 1),lists)
            assertEquals(3,cache.peek(parent)?.size)
            assertEquals(listOf(".hidden","alpha","zeta"),view(parent,0,true))
            assertEquals(mapOf(desktop to 1),lists)
            time=2000
            assertEquals(listOf("alpha","zeta"),view(parent,0,false))
            assertEquals(mapOf(desktop to 2),lists)
            cache.clear()
            assertEquals(listOf(".hidden","zeta","alpha"),view(parent,1,true))
            assertEquals(mapOf(desktop to 3),lists)
            val successor=owner.copy(epoch="f".repeat(64))
            val successorTree=Docs.buildTreeDocumentUri(authority,dev.myfm.centeral.linkedTreeId(successor))
            val samePeer=Docs.buildDocumentUriUsingTree(successorTree,desktop)
            assertNotEquals(parent,samePeer)
            // Different full typed owner key: cannot see or satisfy the old
            // owner's cache; the synthetic provider rejects the unowned tree.
            assertNull(cache.peek(samePeer))
            assertTrue(runCatching{view(samePeer,0,false)}.isFailure)
            assertNull(cache.peek(samePeer))
            assertEquals(3,cache.peek(parent)?.size)
        } finally {finish.countDown();cache.clear();scope.cancel();dir.deleteRecursively()}
    }

}
