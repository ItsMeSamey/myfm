package dev.myfm.centeral

import android.content.pm.ProviderInfo
import android.os.CancellationSignal
import android.os.Process
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.system.ErrnoException
import dev.myfm.RemoteFiles
import dev.myfm.Item
import dev.myfm.linkedDigest
import dev.myfm.DeviceCatalog
import dev.myfm.changePartition
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowBinder
import org.robolectric.shadows.ShadowContentResolver

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RemoteDocumentsTest {
    private val app = RuntimeEnvironment.getApplication()
    private val authority = app.packageName + ".centeral"
    private val account = "a".repeat(64)
    private val peer = account + "_" + "b".repeat(64)
    private val share = "$peer.share"
    private val note = "$peer.note"
    private val identity = com.smallthingz.mysync.client.Identity(account,"c".repeat(64),"d".repeat(64))
    private val tree = Docs.buildTreeDocumentUri(authority, linkedTreeId(identity))
    private val files = RemoteFiles(app.contentResolver,centeralAuthority=authority)
    private val root = files.root(tree)
    private val noteUri = Docs.buildDocumentUriUsingTree(tree, note)
    private val volume = "$peer.volume"
    private var disk: JSONObject? = null
    private var returned = volume
    private var current = account
    private var listed = peer
    private var deviceLabel="Directory"
    private var name: String? = null
    private var thumbVersion:String?=null
    private var bytes = "old".toByteArray()
    private val backend = object : Folders {
        override fun account(signal: CancellationSignal?) = current
        override fun bind(uri: android.net.Uri): Folders { exactLinkedIdentity(identity,linkedTreeIdentity(uri));return this }
        override fun write(id:String,offset:Long,bytes:ByteArray):Int {
            val pos=offset.toInt();this@RemoteDocumentsTest.bytes=this@RemoteDocumentsTest.bytes.copyOf(maxOf(this@RemoteDocumentsTest.bytes.size,pos+bytes.size));bytes.copyInto(this@RemoteDocumentsTest.bytes,pos);return bytes.size
        }
        override fun list(id: String?, signal: CancellationSignal?) = when (id) {
            null -> JSONArray().put(stat(listed))
            peer -> JSONArray().put(stat(if (disk?.optBoolean("mounted") == true) volume else share))
            share -> JSONArray().apply { if (name != null) put(stat(note)) }
            else -> error("Not a directory")
        }
        override fun stat(id: String, signal: CancellationSignal?) = JSONObject().apply {
            put("id",id)
            put("name", if (id == note) requireNotNull(name) else if(id==listed)deviceLabel else "Directory")
            put("mime", if (id == note) "text/plain" else Doc.MIME_TYPE_DIR)
            put("writable", id == note || id == share)
            put("size",bytes.size)
            if(id==note)thumbVersion?.let { put("thumbnailVersion",it) }
            if (id == share || id == volume) put("partition",disk)
        }
        override fun read(id: String, offset: Long, length: Int, signal: CancellationSignal?) =
            bytes.copyOfRange(offset.toInt(), offset.toInt() + length)
        override fun change(op: String, id: String, fields: JSONObject.() -> Unit): JSONObject {
            val args = JSONObject().apply(fields)
            when (op) {
                "create", "rename" -> {
                    name = args.getString("name")
                    return stat(note)
                }
                "mount" -> {
                    assertEquals(share,id)
                    disk!!.put("mounted",true).put("canUnmount",true)
                    return JSONObject().put("ok",true).put("id",returned)
                }
                "unmount" -> {
                    assertEquals(volume,id)
                    disk!!.put("mounted",false)
                }
                "delete" -> name = null
                "truncate" -> bytes = byteArrayOf()
                "write" -> {
                    val pos = args.getInt("offset")
                    val block = args.getString("hex").hexToByteArray()
                    bytes = bytes.copyOf(maxOf(bytes.size, pos + block.size))
                    block.copyInto(bytes,pos)
                    return JSONObject().put("written", block.size)
                }
                else -> error(op)
            }
            return JSONObject().put("ok", true)
        }
    }
    private val provider = RemoteDocuments().apply {
        attachInfo(app, ProviderInfo().also { it.authority = authority; it.grantUriPermissions = true })
        folders = backend
        ShadowContentResolver.registerProviderInternal(authority, this)
    }

    private fun partition() = JSONObject().put("device","nvme0n1p6").put("filesystem","xfs")
        .put("bytes",123456789012L).put("mounted",false).put("canUnmount",false)

    @Test fun cancelledOpenNeverBindsStatsOrAdmitsTruncation() {
        var binds=0
        var stats=0
        name="note"
        val port=object:Folders by backend {
            override fun bind(uri:android.net.Uri):Folders { binds++;backend.bind(uri);return this }
            override fun stat(id:String,signal:CancellationSignal?):JSONObject {
                stats++
                return backend.stat(id,signal).also { signal?.cancel() }
            }
        }
        provider.folders=port
        try {
            val cancelled=CancellationSignal().apply { cancel() }
            assertThrows(android.os.OperationCanceledException::class.java){provider.openFile(noteUri,"wt",cancelled)}
            assertEquals(0,binds);assertEquals(0,stats)
            assertThrows(android.os.OperationCanceledException::class.java){provider.openFile(noteUri,"wt",CancellationSignal())}
            assertEquals(1,binds);assertEquals(1,stats)
            assertArrayEquals("old".toByteArray(),bytes)
        } finally { provider.folders=backend }
    }

    @Test fun deviceSelectorDisplayNameIsNotAFilePath(){
        deviceLabel="Phone/Tablet"
        assertEquals(deviceLabel,DeviceCatalog(app).all(tree).single().current.name)
    }

    @Test fun successorEpochNeverRetargetsExistingTree() {
        val stale=Docs.buildTreeDocumentUri(authority,linkedTreeId(identity.copy(epoch="e".repeat(64))))
        assertThrows(IllegalStateException::class.java) {
            files.list(files.root(stale))
        }
    }

    @Test fun typedRootChildrenUseOnlyOriginalOwnerConfirmedOperationButMetadataStillInspects() {
        var identityCalls=0;var typedCalls=0
        var observed=identity
        var cancelDuringRoots=false
        val typed=object:Folders by backend {
            private lateinit var expected:com.smallthingz.mysync.client.Identity
            override fun bind(uri:android.net.Uri):Folders {
                expected=linkedTreeIdentity(uri);return this
            }
            override fun account(signal:CancellationSignal?):String {
                identityCalls++;signal?.throwIfCanceled()
                requireCurrentLinkedOwner(expected,observed)
                return expected.account
            }
            override fun roots(expectedAccount:String,signal:CancellationSignal?):JSONArray {
                typedCalls++;signal?.throwIfCanceled()
                require(expected.account==expectedAccount)
                // Synthetic typed transport follows the pinned AAR's
                // original mode8 identity check before supplying any rows.
                requireCurrentLinkedOwner(expected,observed)
                val rows=backend.list(null,signal)
                if(cancelDuringRoots)signal?.cancel()
                return rows
            }
            override fun list(id:String?,signal:CancellationSignal?):JSONArray {
                error("Root must use the owner-confirmed port")
            }
        }
        provider.folders=typed
        try {
            assertEquals(peer,Docs.getDocumentId(files.list(root).single().uri))
            assertEquals(0,identityCalls);assertEquals(1,typedCalls)
            assertEquals("Devices",files.stat(root).name)
            assertEquals(1,identityCalls);assertEquals(1,typedCalls)
            observed=identity.copy(epoch="e".repeat(64))
            assertThrows(LinkedIdentityChanged.Provider::class.java) {files.list(root)}
            assertEquals(1,identityCalls);assertEquals(2,typedCalls)
            observed=identity.copy(account="f".repeat(64))
            assertThrows(LinkedIdentityChanged.Account::class.java) {files.list(root)}
            assertEquals(1,identityCalls);assertEquals(3,typedCalls)
            observed=identity.copy(local="f".repeat(64))
            assertThrows(LinkedIdentityChanged.Account::class.java) {files.list(root)}
            assertEquals(1,identityCalls);assertEquals(4,typedCalls)
            observed=identity
            val children=Docs.buildChildDocumentsUriUsingTree(tree,Docs.getDocumentId(root))
            val forged=children.buildUpon().appendQueryParameter("extra","1").build()
            assertThrows(IllegalArgumentException::class.java) {
                provider.query(forged,null,android.os.Bundle.EMPTY,null).close()
            }
            assertEquals(4,typedCalls)
            val cancelled=CancellationSignal().apply{cancel()}
            assertThrows(android.os.OperationCanceledException::class.java) {
                provider.query(children,null,android.os.Bundle.EMPTY,cancelled).close()
            }
            assertEquals(4,typedCalls)
            cancelDuringRoots=true
            assertThrows(android.os.OperationCanceledException::class.java) {
                provider.query(children,null,android.os.Bundle.EMPTY,CancellationSignal()).close()
            }
            assertEquals(5,typedCalls);assertEquals(1,identityCalls)
            println("ACTUAL_ROOT_QUERY_PORT_COUNT typed=5 metadata=1 oldOwnerErrors=3")
        } finally {provider.folders=backend}
    }

    @Test fun defaultRootChildrenRetainIndependentAccountCheckBeforeList() {
        var accounts=0;var lists=0
        val ordinary=object:Folders by backend {
            override fun bind(uri:android.net.Uri):Folders {backend.bind(uri);return this}
            override fun roots(expectedAccount:String,signal:CancellationSignal?)=checkedRoots(expectedAccount,signal)
            override fun account(signal:CancellationSignal?):String {accounts++;return backend.account(signal)}
            override fun list(id:String?,signal:CancellationSignal?):JSONArray {lists++;return backend.list(id,signal)}
        }
        provider.folders=ordinary
        try {
            assertEquals(peer,Docs.getDocumentId(files.list(root).single().uri))
            assertEquals(1,accounts);assertEquals(1,lists)
            current="f".repeat(64)
            assertThrows(IllegalArgumentException::class.java) {files.list(root)}
            assertEquals(2,accounts);assertEquals(1,lists)
        } finally {provider.folders=backend}
    }

    @Test fun thumbnailCapabilityMustBeExplicitAndVersioned() {
        name="sample.png"
        val parent=files.list(files.list(root).single().uri).single().uri
        assertNull(files.list(parent).single().thumbnailVersion)
        thumbVersion="invalid"
        assertNull(files.list(parent).single().thumbnailVersion)
        thumbVersion="a".repeat(64)
        assertEquals(thumbVersion,files.list(parent).single().thumbnailVersion)
        thumbVersion="b".repeat(64)
        assertEquals(thumbVersion,files.stat(noteUri).thumbnailVersion)
    }

    @Test fun listingSignalReachesOriginalBackendAndRejectsPartialResult() {
        val signal=CancellationSignal()
        var accounts=0;var lists=0
        val cancellable=object:Folders by backend {
            // Kotlin delegation would otherwise forward the default method
            // to backend rather than exercise the actual signal overrides.
            override fun roots(expectedAccount:String,signal:CancellationSignal?) =
                checkedRoots(expectedAccount,signal)
            override fun account(signalArg: CancellationSignal?):String {
                assertSame(signal,signalArg);accounts++
                return backend.account(signalArg)
            }
            override fun list(id: String?,signalArg: CancellationSignal?):JSONArray {
                assertSame(signal,signalArg);lists++
                signal.cancel()
                return backend.list(id,signalArg)
            }
            override fun bind(uri: android.net.Uri): Folders {
                backend.bind(uri);return this
            }
        }
        provider.folders=cancellable
        try {
            val children=Docs.buildChildDocumentsUriUsingTree(tree,Docs.getDocumentId(root))
            assertThrows(android.os.OperationCanceledException::class.java) {
                provider.query(children,null,android.os.Bundle.EMPTY,signal).close()
            }
            assertEquals(1,accounts);assertEquals(1,lists)
            assertThrows(android.os.OperationCanceledException::class.java) {
                provider.query(children,null,android.os.Bundle.EMPTY,signal).close()
            }
            val cancelled=RemoteFiles(app.contentResolver,centeralAuthority=authority,queryCancellation=signal)
            assertThrows(android.os.OperationCanceledException::class.java) { cancelled.list(root) }
            assertEquals(1,accounts);assertEquals(1,lists)
        } finally { provider.folders=backend }
    }

    @Test fun thumbnailVersionIsExactlyAsciiLowerHex() {
        val valid="0123456789abcdef".repeat(4)
        assertTrue(isCanonicalHex64(valid))
        for (invalid in listOf("",valid.dropLast(1),valid+"0",valid.uppercase(),
            valid.replace('a','Ａ'),valid.replace('0','٠'),valid.replace('a','\u0000'))) {
            assertFalse(isCanonicalHex64(invalid))
        }
    }

    @Test fun directDigestUsesOnlyExactCurrentOwnerItemSizeAndVersion() {
        name="sample.txt"
        val actual=java.security.MessageDigest.getInstance("SHA-256").digest(bytes)
        val hash=actual.toHexString()
        val version="a".repeat(64)
        var advertised:String?=version
        var reportedSize=bytes.size.toLong()
        var bindCalls=0;var statCalls=0;var digestCalls=0
        var failure:Exception?=null
        val port=object:Folders by backend {
            override fun bind(uri:android.net.Uri):Folders {
                backend.bind(uri);bindCalls++;return this
            }
            override fun stat(id:String,signal:CancellationSignal?):JSONObject {
                assertEquals(note,id);statCalls++
                return backend.stat(id,signal).apply {
                    put("size",reportedSize)
                    advertised?.let { put("digestVersion",it) }
                }
            }
            override fun digest(id:String,size:Long,versionArg:String,signal:CancellationSignal?):String {
                digestCalls++
                assertEquals(note,id);assertEquals(bytes.size.toLong(),size);assertEquals(version,versionArg)
                failure?.let { throw it }
                return hash
            }
        }
        val item=Item(noteUri,authority to note,requireNotNull(name),false,bytes.size.toLong(),"text/plain")
        assertArrayEquals(actual,linkedDigest(item,item.size,authority,port))
        assertEquals(1,bindCalls);assertEquals(1,statCalls);assertEquals(1,digestCalls)
        // An absent capability is the only ordinary fallback for an eligible linked file.
        advertised=null;reportedSize=-1
        assertNull(linkedDigest(item,item.size,authority,port))
        assertEquals(1,digestCalls)
        advertised=version;reportedSize=item.size+1
        assertThrows(IllegalStateException::class.java) { linkedDigest(item,item.size,authority,port) }
        reportedSize=item.size;advertised="A".repeat(64)
        assertThrows(IllegalStateException::class.java) { linkedDigest(item,item.size,authority,port) }
        assertEquals(1,digestCalls)
        advertised=version;failure=java.io.IOException("Original digest outcome unknown")
        val rejected=assertThrows(java.io.IOException::class.java) { linkedDigest(item,item.size,authority,port) }
        assertSame(failure,rejected);assertEquals(2,digestCalls)
        // Neither a forged owned URI nor a generic SAF provider can open the typed port.
        val binds=bindCalls;val stats=statCalls
        val forged=noteUri.buildUpon().appendQueryParameter("extra","value").build()
        assertThrows(IllegalArgumentException::class.java) { linkedDigest(item.copy(ref=forged),item.size,authority,port) }
        val wrongId="e".repeat(64)+"_"+"b".repeat(64)+".note"
        val wrong=Docs.buildDocumentUriUsingTree(tree,wrongId)
        assertThrows(IllegalArgumentException::class.java) { linkedDigest(item.copy(ref=wrong,id=authority to wrongId),item.size,authority,port) }
        val stale=Docs.buildTreeDocumentUri(authority,linkedTreeId(identity.copy(epoch="e".repeat(64))))
        val staleUri=Docs.buildDocumentUriUsingTree(stale,note)
        assertThrows(IllegalStateException::class.java) { linkedDigest(item.copy(ref=staleUri),item.size,authority,port) }
        val generic=Docs.buildDocumentUriUsingTree(Docs.buildTreeDocumentUri("other.provider","tree"),"file")
        assertNull(linkedDigest(item.copy(ref=generic),item.size,authority,port))
        assertNull(linkedDigest(item,256L*1024*1024+1,authority,port))
        assertEquals(binds,bindCalls);assertEquals(stats,statCalls);assertEquals(2,digestCalls)
    }

    @Test fun retiredTreeFailureSurvivesPrivateProviderAndFreshRosterIsExplicit() {
        val successor=identity.copy(epoch="e".repeat(64))
        val freshTree=Docs.buildTreeDocumentUri(authority,linkedTreeId(successor))
        var attempts=0;var selected=0
        val port=object:Folders by backend {
            override fun bind(uri:android.net.Uri):Folders {
                attempts++
                requireCurrentLinkedOwner(linkedTreeIdentity(uri),successor)
                selected++
                return this
            }
        }
        provider.folders=port
        try {
            assertThrows(LinkedIdentityChanged.Provider::class.java) { files.list(root) }
            assertEquals(1,attempts);assertEquals(0,selected)
            val fresh=DeviceCatalog(app).all(freshTree).single()
            assertEquals(freshTree,fresh.tree)
            assertEquals(peer,Docs.getDocumentId(fresh.current.uri))
            assertEquals(2,attempts);assertEquals(1,selected)
            assertThrows(LinkedIdentityChanged.Provider::class.java) { files.list(root) }
            assertEquals(3,attempts);assertEquals(1,selected)
        } finally { provider.folders=backend }
    }

    @Test fun devicePartitionMountAndUnmount() {
        disk = partition()
        val device = DeviceCatalog(app).all(tree).single()
        val before = files.list(device.current.uri).single()
        val part = requireNotNull(before.partition)
        assertEquals("nvme0n1p6",part.device)
        assertEquals("xfs",part.filesystem)
        assertEquals(123456789012L,part.bytes)
        assertFalse(part.mounted)
        assertFalse(part.canUnmount)
        assertEquals(0,before.flags and (Doc.FLAG_SUPPORTS_RENAME or Doc.FLAG_SUPPORTS_DELETE))
        val opened = requireNotNull(files.changePartition(backend,device,before))
        assertEquals(volume, Docs.getDocumentId(opened.uri))
        assertTrue(requireNotNull(opened.partition).canUnmount)
        assertNull(files.changePartition(backend,device,opened))
        assertFalse(requireNotNull(files.list(device.current.uri).single().partition).canUnmount)
    }

    @Test fun protectedDiskAndUnexpectedMountHandle() {
        disk = partition().put("mounted",true)
        val device = DeviceCatalog(app).all(tree).single()
        val protectedDisk = files.list(device.current.uri).single()
        assertThrows(IllegalArgumentException::class.java) { files.changePartition(backend,device,protectedDisk) }
        disk = partition()
        returned = "different.volume"
        val row = files.list(device.current.uri).single()
        assertThrows(IllegalStateException::class.java) { files.changePartition(backend,device,row) }
    }

    @Test fun linkedFoldersThroughMyFm() {
        val device = files.list(root).single()
        assertTrue(device.directory)
        assertEquals(0, device.flags)
        val parent = files.list(device.uri).single().uri
        assertEquals(noteUri, files.create(parent, "example.txt", false))
        files.rename(parent, noteUri, "renamed.txt")
        assertEquals("renamed.txt", files.stat(noteUri).name)
        files.delete(noteUri)
        assertTrue(files.list(parent).isEmpty())
    }

    @Test fun staleTreeAndMixedAccountRowsAreRejected() {
        listed = "c".repeat(64) + "_" + "d".repeat(64)
        assertThrows(IllegalArgumentException::class.java) { files.list(root) }
        current = listed.substringBefore('_')
        assertThrows(IllegalArgumentException::class.java) { files.list(root) }
        assertThrows(IllegalArgumentException::class.java) {
            files.stat(Docs.buildDocumentUriUsingTree(tree, listed))
        }
    }

    @Test fun outsideViewerCannotListOrWrite() {
        name = "note.txt"
        ShadowBinder.setCallingUid(Process.myUid() + 1)
        try {
            assertThrows(SecurityException::class.java) { provider.call("android:deleteDocument",null,null) }
            assertThrows(SecurityException::class.java) { provider.openFile(noteUri,"wt") }
            assertThrows(SecurityException::class.java) {
                provider.query(Docs.buildChildDocumentsUriUsingTree(tree, share),null,null,null,null)
            }
            provider.query(noteUri,arrayOf(Doc.COLUMN_FLAGS),null,null,null).use {
                assertTrue(it.moveToFirst())
                assertEquals(0,it.getInt(0))
            }
        } finally { ShadowBinder.reset() }
    }

    @Test fun unknownProxyWriteRetiresExactHandleWithoutReplay(){
        var writes=0;var changes=0
        val uncertain=object:Folders by backend {
            override fun write(id:String,offset:Long,bytes:ByteArray):Int {
                writes++
                backend.write(id,offset,bytes) // fixture effect really occurred
                throw java.io.IOException("Original write outcome unknown")
            }
        }
        val handle=RemoteHandle(uncertain,note,bytes.size.toLong(),"rw",true){changes++}
        handle.prepare()
        assertThrows(ErrnoException::class.java){handle.onWrite(0,1,byteArrayOf(9))}
        assertEquals(9,bytes[0].toInt());assertEquals(1,writes)
        assertThrows(ErrnoException::class.java){handle.onWrite(0,1,byteArrayOf(8))}
        assertThrows(ErrnoException::class.java){handle.onFsync()}
        assertThrows(ErrnoException::class.java){handle.onGetSize()}
        assertThrows(ErrnoException::class.java){handle.onRead(0,1,ByteArray(1))}
        assertEquals(1,writes);assertEquals(9,bytes[0].toInt())
        handle.onRelease()
        assertEquals(1,changes)
    }

    @Test fun proxyTruncatesAppendsAndReadsWithOffsets() {
        var changes = 0
        fun open(mode: String, writable: Boolean = true) =
            RemoteHandle(backend, note, bytes.size.toLong(), mode, writable) { changes++ }.apply { prepare() }
        assertThrows(IllegalArgumentException::class.java) { open("wt", false) }
        open("wt").apply {
            assertEquals(0L, onGetSize())
            assertEquals(2, onWrite(0, 2, byteArrayOf(1, 2)))
            onRelease()
        }
        open("wa").apply {
            assertEquals(1, onWrite(0, 1, byteArrayOf(3)))
            onRelease()
        }
        open("r", false).apply {
            val result = ByteArray(2)
            assertEquals(2, onRead(1, 2, result))
            assertArrayEquals(byteArrayOf(2, 3), result)
            assertEquals(0, onRead(3, 2, result))
            assertThrows(ErrnoException::class.java) { onWrite(0, 2, result) }
            onRelease()
        }
        assertEquals(2, changes)
    }
}
