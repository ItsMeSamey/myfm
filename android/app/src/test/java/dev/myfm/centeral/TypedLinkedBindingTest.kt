// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract as Docs
import com.smallthingz.mysync.client.Identity
import dev.myfm.DevicePath
import org.json.JSONArray
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],manifest=Config.NONE,application=Application::class)
class TypedLinkedBindingTest{
    private val app get()=RuntimeEnvironment.getApplication() as Application
    private val owner=Identity("a".repeat(64),"b".repeat(64),"c".repeat(64))
    @Test fun exactTreeIncludesDeviceAndEpochAndRejectsOldBareAccount(){
        val authority=app.packageName+".centeral"
        val tree=Docs.buildTreeDocumentUri(authority,linkedTreeId(owner))
        val uri=Docs.buildDocumentUriUsingTree(tree,owner.account+"_"+"d".repeat(64)+".file")
        assertEquals(owner,linkedTreeIdentity(uri))
        exactLinkedIdentity(owner,linkedTreeIdentity(uri))
        assertThrows(IllegalStateException::class.java){exactLinkedIdentity(owner,owner.copy(epoch="e".repeat(64)))}
        assertThrows(IllegalStateException::class.java){exactLinkedIdentity(owner,owner.copy(local="e".repeat(64)))}
        val legacy=Docs.buildTreeDocumentUri(authority,"devices_"+owner.account)
        assertThrows(IllegalArgumentException::class.java){linkedTreeIdentity(legacy)}
        assertNull(DevicePath.decode(JSONArray().put(legacy.toString()).put(JSONArray().put(Docs.buildDocumentUriUsingTree(legacy,"device").toString()).put("Old"))))
        assertThrows(IllegalArgumentException::class.java){Centeral(app).bind(Docs.buildTreeDocumentUri("foreign.provider",linkedTreeId(owner)))}
    }
    @Test fun typedOwnerMismatchRequiresFreshSelectionRatherThanOldRetry() {
        requireCurrentLinkedOwner(owner,owner)
        assertThrows(LinkedIdentityChanged.Account::class.java) {
            requireCurrentLinkedOwner(owner,owner.copy(local="e".repeat(64)))
        }
        assertThrows(LinkedIdentityChanged.Account::class.java) {
            requireCurrentLinkedOwner(owner,owner.copy(account="e".repeat(64)))
        }
        assertThrows(LinkedIdentityChanged.Provider::class.java) {
            requireCurrentLinkedOwner(owner,owner.copy(epoch="e".repeat(64)))
        }
        // A fresh selection is a different tree, not a changed old path.
        val authority=app.packageName+".centeral"
        val oldTree=Docs.buildTreeDocumentUri(authority,linkedTreeId(owner))
        val fresh=owner.copy(epoch="e".repeat(64))
        val freshTree=Docs.buildTreeDocumentUri(authority,linkedTreeId(fresh))
        assertNotEquals(oldTree,freshTree)
        assertEquals(owner,linkedTreeIdentity(oldTree))
        assertEquals(fresh,linkedTreeIdentity(freshTree))
    }
    @Test fun pendingExplicitPickerRestoresExactOldEpochOnly(){
        val pending=SafShareSelection(owner,true)
        assertEquals(pending,SafShareSelection.restore(pending.save()))
        val old=pending.save().apply{remove("epoch")}
        assertNull(SafShareSelection.restore(old))
        val restored=requireNotNull(SafShareSelection.restore(pending.save()))
        assertThrows(IllegalStateException::class.java){exactLinkedIdentity(restored.owner,owner.copy(epoch="e".repeat(64)))}
        assertTrue(app.contentResolver.persistedUriPermissions.isEmpty())
    }
    @Test fun registryOnlyExplicitGrantAndExactAccountDeviceRevision(){
        val resolver=app.contentResolver
        val prefs=app.getSharedPreferences("linked-folder-grants",Application.MODE_PRIVATE)
        prefs.edit().clear().commit();resolver.persistedUriPermissions.clear()
        val tree=Docs.buildTreeDocumentUri("owned.test.documents","root")
        val registry=SafShareRegistry(app)
        try {
            assertThrows(IllegalArgumentException::class.java){registry.add(owner,tree,"Owned",true,Intent.FLAG_GRANT_READ_URI_PERMISSION)}
            assertTrue(registry.list(owner).isEmpty())
            assertTrue(resolver.persistedUriPermissions.isEmpty())
            val read=registry.add(owner,tree,"Owned",false,Intent.FLAG_GRANT_READ_URI_PERMISSION)
            val before=prefs.all.toMap()
            assertEquals(read,registry.add(owner,tree,"Owned",false,Intent.FLAG_GRANT_READ_URI_PERMISSION))
            assertEquals(before,prefs.all)
            assertTrue(registry.list(owner.copy(local="e".repeat(64))).isEmpty())
            assertTrue(registry.list(owner.copy(account="e".repeat(64))).isEmpty())
            // Provider generation changes don't silently retarget requests;
            // the explicit durable share is still available to a fresh owner pass.
            assertEquals(read,registry.list(owner.copy(epoch="e".repeat(64))).single())
            val write=registry.add(owner,tree,"Owned",true,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            assertEquals(read.id,write.id);assertEquals(read.revision+1,write.revision);assertTrue(write.writable)
            assertNotEquals(read.grant(),registry.current(owner,read.id))
            assertThrows(IllegalStateException::class.java){registry.remove(owner,read)}
            registry.remove(owner,write)
            assertTrue(registry.list(owner).isEmpty())
            // Existing local same-tree access may own this OS permission;
            // remote record deletion suffices to withdraw the host grant.
            assertTrue(resolver.persistedUriPermissions.any{it.uri==tree})
            assertNull(registry.current(owner,write.id))
        }finally{prefs.edit().clear().commit();resolver.persistedUriPermissions.clear()}
    }
}
