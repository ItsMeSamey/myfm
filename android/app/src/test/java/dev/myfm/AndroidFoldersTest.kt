package dev.myfm

import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.database.MatrixCursor
import android.os.Bundle
import android.os.OperationCanceledException
import java.nio.file.AccessDeniedException
import java.nio.file.NoSuchFileException
import java.nio.file.NotDirectoryException
import kotlinx.coroutines.CancellationException
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.File
import java.io.IOException

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35])
class AndroidFoldersTest {
    private val home = File("/storage/emulated/0")
    private fun tree(id: String) = Docs.buildTreeDocumentUri("com.android.externalstorage.documents",id)

    @Test fun exactScope() {
        val folder = AndroidFolder.find(home,home.resolve("Android/data/example/files"))!!
        assertTrue(folder.covers(tree("primary:Android/data")))
        assertTrue(folder.covers(tree("primary:Android/data/example")))
        for (id in listOf("primary:Android","primary:Android/obb","primary:Android/data/ex","ABCD-1234:Android/data"))
            assertFalse(folder.covers(tree(id)))
        for (name in listOf("Android/database","Android/media","Android/obb/../data","Downloads/Android/data"))
            assertNull(AndroidFolder.find(home,home.resolve(name)))
        assertFalse(folder.covers(android.net.Uri.parse("content://com.android.externalstorage.documents/tree")))
        assertFalse(folder.covers(android.net.Uri.parse("content://com.android.externalstorage.documents/tree/primary%3AAndroid%2Fdata/document/other")))
        assertFalse(folder.covers(tree("primary:Android/data/example-other")))
        val obb = AndroidFolder.find(home,File("/storage/CAFE-1234/Android/obb"))!!
        assertEquals("CAFE-1234:Android/obb",obb.id)
        assertTrue(obb.covers(tree(obb.id)))
    }

    @Test fun authorizedReadersBeforeOwnerFilteredStorage() {
        val tried = mutableListOf<Mode>()
        val enabled = setOf(Mode.Root,Mode.Shizuku)
        androidEntries(enabled,{ error("unexpected picker") }) { tried.add(it); emptyList() }
        assertEquals(listOf(Mode.Root),tried)
        tried.clear()
        androidEntries(enabled,{ error("unexpected picker") }) {
            tried.add(it)
            if (it == Mode.Root) throw IOException()
            emptyList()
        }
        assertEquals(listOf(Mode.Root,Mode.Shizuku),tried)
        androidEntries(emptySet(),{ emptyList() }) { error("ungranted reader") }
        androidEntries(emptySet(),{ throw SecurityException() }) { assertEquals(Mode.Local,it); emptyList() }
    }
    @Test fun emptyGrantedAndEmptyLocalAreSuccessfulNotPermissionFailures() {
        assertTrue(androidEntries(emptySet(),{ emptyList() }) { error("must not fall through") }.isEmpty())
        assertTrue(androidEntries(emptySet(),{ null }) { mode ->
            assertEquals(Mode.Local,mode); emptyList()
        }.isEmpty())
    }

    @Test fun actualDenialDoesNotMaskProviderFailureOrMissingDirectory() {
        val denied=AccessDeniedException("owned-folder")
        val access=assertThrows(ScopedFolderReadFailure::class.java) {
            androidEntries(emptySet(),{ null }) { throw denied }
        }
        assertTrue(access.accessDenied);assertEquals("Local folder: Access denied: owned-folder",access.message)
        assertSame(denied,access.cause)

        val provider=IOException("Folder provider returned no listing cursor")
        val unavailable=assertThrows(ScopedFolderReadFailure::class.java) {
            androidEntries(emptySet(),{throw provider}) {throw denied}
        }
        assertFalse(unavailable.accessDenied);assertSame(provider,unavailable.cause)
        assertEquals("Granted folder: Folder provider returned no listing cursor",unavailable.message)
        assertSame(denied,unavailable.suppressed.single().cause)

        val missing=NoSuchFileException("owned-folder")
        val missingFailure=assertThrows(ScopedFolderReadFailure::class.java) {
            androidEntries(emptySet(),{null}) {throw missing}
        }
        assertFalse(missingFailure.accessDenied);assertSame(missing,missingFailure.cause)
        assertEquals("Local folder: Folder not found: owned-folder",missingFailure.message)
        val notDirectory=NotDirectoryException("owned-file")
        val wrongType=assertThrows(ScopedFolderReadFailure::class.java) {
            androidEntries(emptySet(),{null}) {throw notDirectory}
        }
        assertFalse(wrongType.accessDenied);assertSame(notDirectory,wrongType.cause)
        assertEquals("Local folder: Not a directory: owned-file",wrongType.message)
    }

    @Test fun cancellationNeverFallsThroughToAnotherReader() {
        val root=CancellationException("owned canceled")
        assertSame(root,assertThrows(CancellationException::class.java) {
            androidEntries(setOf(Mode.Root),{error("must not fall through")}) {
                assertEquals(Mode.Root,it);throw root
            }
        })
        val grant=OperationCanceledException("owned provider canceled")
        assertSame(grant,assertThrows(OperationCanceledException::class.java) {
            androidEntries(emptySet(),{throw grant}) {error("must not fall through")}
        })
    }

    @Test fun actualProviderCursorEmptyPartialAndErrorStayDistinct() {
        val id="primary:Android/data/example"
        val uri=tree(id)
        val columns=arrayOf(Doc.COLUMN_DOCUMENT_ID,Doc.COLUMN_DISPLAY_NAME,Doc.COLUMN_MIME_TYPE,Doc.COLUMN_SIZE,Doc.COLUMN_LAST_MODIFIED)
        fun cursor(vararg extras: Pair<String,Any>):MatrixCursor = MatrixCursor(columns).apply {
            setExtras(Bundle().apply {
                for((key,value) in extras) when(value) {
                    is Boolean -> putBoolean(key,value)
                    is String -> putString(key,value)
                    else -> error("unexpected fixture extra")
                }
            })
        }
        val empty=cursor()
        assertTrue(readAndroidFolderRows(empty,uri,id,home).isEmpty())
        assertTrue(empty.isClosed)
        val missing=assertThrows(IOException::class.java) {readAndroidFolderRows(null,uri,id,home)}
        assertEquals("Folder provider returned no listing cursor",missing.message)
        val loading=cursor(Docs.EXTRA_LOADING to true).apply {
            addRow(arrayOf<Any>("$id/owned.txt","owned.txt","text/plain",3L,1L))
        }
        val partial=assertThrows(IOException::class.java) {readAndroidFolderRows(loading,uri,id,home)}
        assertEquals("Folder provider listing is incomplete (still loading)",partial.message)
        assertTrue(loading.isClosed)
        val unavailable=cursor(Docs.EXTRA_ERROR to "owned provider I/O failure").apply {
            addRow(arrayOf<Any>("$id/owned.txt","owned.txt","text/plain",3L,1L))
        }
        val error=assertThrows(IOException::class.java) {readAndroidFolderRows(unavailable,uri,id,home)}
        assertEquals("Folder provider error: owned provider I/O failure",error.message)
        assertTrue(unavailable.isClosed)
        // A partial response cannot become a successful empty directory.
        val denied=AccessDeniedException("owned-folder")
        val partialFailure=assertThrows(ScopedFolderReadFailure::class.java) {
            androidEntries(emptySet(),{throw partial}) {throw denied}
        }
        assertFalse(partialFailure.accessDenied);assertSame(partial,partialFailure.cause)
    }

}
