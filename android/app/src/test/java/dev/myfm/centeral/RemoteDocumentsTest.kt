package dev.myfm.centeral

import android.content.pm.ProviderInfo
import android.os.CancellationSignal
import android.os.Process
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.system.ErrnoException
import dev.myfm.RemoteFiles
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
    private val tree = Docs.buildTreeDocumentUri(authority, "devices_$account")
    private val files = RemoteFiles(app.contentResolver)
    private val root = files.root(tree)
    private val noteUri = Docs.buildDocumentUriUsingTree(tree, note)
    private var current = account
    private var listed = peer
    private var name: String? = null
    private var bytes = "old".toByteArray()
    private val backend = object : Folders {
        override fun account() = current
        override fun list(id: String?) = when (id) {
            null -> JSONArray().put(stat(listed))
            peer -> JSONArray().put(stat(share))
            share -> JSONArray().apply { if (name != null) put(stat(note)) }
            else -> error("Not a directory")
        }
        override fun stat(id: String, signal: CancellationSignal?) = JSONObject().apply {
            put("id",id)
            put("name", if (id == note) requireNotNull(name) else "Directory")
            put("mime", if (id == note) "text/plain" else Doc.MIME_TYPE_DIR)
            put("writable", id == note || id == share)
            put("size",bytes.size)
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
