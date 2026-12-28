package dev.myfm

import android.provider.DocumentsContract as Docs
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
}
