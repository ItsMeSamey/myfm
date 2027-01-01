package dev.myfm

import android.content.Intent
import android.content.ComponentName
import android.content.pm.PackageManager
import android.provider.DocumentsContract as Docs
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35])
class IntegrationTest {
    @Test fun nestedArchivePanesRestoreAndGoUp() {
        val outer = ArchiveSource("/storage/emulated/0/Download/books.tar")
        val nested = ArchiveSource("set/comics.cbz",outer)
        val saved = ArchiveLocation(nested,"pages/one").encode()
        val restored = requireNotNull(ArchiveLocation.decode(saved))
        assertEquals("one",restored.name)
        assertEquals("pages",restored.parent()?.name)
        val root = requireNotNull(restored.parent()?.parent())
        assertEquals("comics.cbz",root.name)
        assertEquals("set",root.parent()?.name)
        assertEquals("books.tar",root.parent()?.parent()?.name)
        assertNull(root.parent()?.parent()?.parent())
    }

    @Test fun deviceBreadcrumbsAreOpaque() {
        val owner = com.smallthingz.mysync.client.Identity("a".repeat(64),"b".repeat(64),"c".repeat(64))
        val tree = Docs.buildTreeDocumentUri("app.itsmesamey.myfm.centeral",dev.myfm.centeral.linkedTreeId(owner))
        fun location(id: String, name: String) = Location(Docs.buildDocumentUriUsingTree(tree,id),name)
        val peer = owner.account + "_" + "d".repeat(64)
        val root = DevicePath(tree,listOf(location(peer,"Desktop")))
        val nested = root.copy(path=root.path + location("$peer.ab_c-12","Music"))
        assertEquals(nested,DevicePath.decode(nested.encode()))
        assertEquals(root,nested.parent())
        assertNull(root.parent())
        val forged = nested.encode().apply { getJSONArray(2).put(0,"content://other/tree/peer/document/x") }
        assertNull(DevicePath.decode(forged))
    }

    @Test fun deviceIcons() {
        assertEquals(R.drawable.mdi_monitor,peerIcon("Office Desktop"))
        assertEquals(R.drawable.mdi_cellphone,peerIcon("Pixel 9"))
        assertEquals(R.drawable.mdi_devices,peerIcon("Study"))
    }

    @Test fun specialFolders() {
        val app = RuntimeEnvironment.getApplication()
        val colors = app.palette()
        val names = listOf("Music","Pictures","DCIM","Android","Download","Documents","Movies","other")
        assertEquals(names.size,names.map(::folderIcon).distinct().size)
        for (name in names) {
            assertTrue(fileGlyph(app,colors,java.io.File(name),true).intrinsicHeight > 0)
            assertEquals(folderIcon(name),folderIcon(name.uppercase()))
        }
    }

    @Test fun controlCanDiscoverProvider() {
        val app = RuntimeEnvironment.getApplication()
        val pm = app.packageManager
        val info = pm.getServiceInfo(ComponentName(app,MyFmProvider::class.java),PackageManager.GET_META_DATA)
        assertTrue(info.exported)
        assertEquals(2,info.metaData.getInt("app.smallthingz.mcp.android.v1.ACCESS_CONTROL_VERSION"))
        val intent = Intent("app.smallthingz.mcp.android.BIND_PROVIDER_V1").setPackage(app.packageName)
        assertEquals(info.name,requireNotNull(pm.resolveService(intent,0)).serviceInfo.name)
        val service = Robolectric.buildService(MyFmProvider::class.java).create()
        try { assertNotNull(service.get().onBind(intent)) } finally { service.destroy() }
    }
}
