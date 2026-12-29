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
    private val provider = object : DocumentsProvider() {
        private val files = mutableMapOf(namespace to dir,desktop to dir.resolve("device").apply { mkdir() },
            laptop to dir.resolve("laptop").apply { mkdir() })
        override fun onCreate() = true
        override fun queryRoots(projection: Array<out String>?) = MatrixCursor(arrayOf("root_id"))
        override fun isChildDocument(parent: String, id: String) = parent == namespace && id in files
        private fun cursor(columns: Array<out String>?, ids: Collection<String>) =
            MatrixCursor(requireNotNull(columns)).apply {
                assertFalse(columns.any { it in setOf(dev.myfm.centeral.PARTITION,dev.myfm.centeral.TRASH,dev.myfm.centeral.THUMBNAIL_VERSION) })
                for (id in ids) {
                    val file = files.getValue(id)
                    newRow().add(Doc.COLUMN_DOCUMENT_ID,id).add(Doc.COLUMN_DISPLAY_NAME,file.name)
                        .add(Doc.COLUMN_SIZE,file.length()).add(Doc.COLUMN_FLAGS,Doc.FLAG_SUPPORTS_DELETE)
                        .add(Doc.COLUMN_MIME_TYPE,if (file.isDirectory) Doc.MIME_TYPE_DIR else "application/octet-stream")
                }
            }
        override fun queryDocument(id: String, projection: Array<out String>?) = cursor(projection,listOf(id))
        override fun queryChildDocuments(parent: String, projection: Array<out String>?, sort: String?) =
            cursor(projection,files.filterValues { it.parentFile == files.getValue(parent) }.keys)
        override fun createDocument(parent: String, type: String, name: String): String {
            val id = java.util.UUID.randomUUID().toString()
            val file = files.getValue(parent).resolve(name)
            check(if (type == Doc.MIME_TYPE_DIR) file.mkdir() else file.createNewFile())
            files[id] = file
            return id
        }
        override fun deleteDocument(id: String) { check(files.getValue(id).delete()); files.remove(id) }
        override fun openDocument(id: String, mode: String, signal: CancellationSignal?) =
            ParcelFileDescriptor.open(files.getValue(id),ParcelFileDescriptor.parseMode(mode))
    }

    @Test fun moveRoundTrip() {
        try {
            provider.attachInfo(app, ProviderInfo().apply {
                authority = this@DocumentTransferTest.authority
                exported = true
                grantUriPermissions = true
                readPermission = android.Manifest.permission.MANAGE_DOCUMENTS
                writePermission = readPermission
            })
            ShadowContentResolver.registerProviderInternal(authority,provider)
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
}
