// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.app.Application
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.SharedPreferences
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
    @Test fun currentGrantReadsOneExactFreshRecordWithoutEnumeratingOtherShares(){
        val prefs=app.getSharedPreferences("linked-folder-grants",Application.MODE_PRIVATE)
        prefs.edit().clear().commit()
        val id="selected_share-with_separator"
        val tree=Docs.buildTreeDocumentUri("owned.test.documents","selected")
        val target=SafShareRegistry.Share(owner.account,owner.local,id,1,tree,"Selected",false)
        fun key(row:SafShareRegistry.Share)="${row.account}_${row.local}_${row.id}"
        val requested=key(target)
        val reads=mutableListOf<String>()
        var enumerations=0
        // Delegate the actual Robolectric SharedPreferences implementation;
        // count its public read entry points, not assumed timing or CPU.
        val observed=object:SharedPreferences by prefs {
            override fun getAll():MutableMap<String,*> {
                enumerations++
                return prefs.all
            }
            override fun getString(key:String?,defValue:String?):String? {
                reads.add(requireNotNull(key))
                return prefs.getString(key,defValue)
            }
        }
        val context=object:ContextWrapper(app) {
            override fun getApplicationContext():Context=this
            override fun getSharedPreferences(name:String?,mode:Int):SharedPreferences{
                assertEquals("linked-folder-grants",name)
                return observed
            }
        }
        val registry=SafShareRegistry(context)
        try {
            val edit=prefs.edit().putString(requested,target.json().toString())
            // Same final ID under different fixed-width owner components
            // must not collide with the requested record.
            val foreignAccount=target.copy(account="d".repeat(64),revision=2)
            val foreignDevice=target.copy(local="e".repeat(64),revision=3)
            for(row in listOf(foreignAccount,foreignDevice))edit.putString(key(row),row.json().toString())
            for(i in 0 until 128){
                val row=target.copy(id="other_$i",tree=Docs.buildTreeDocumentUri("owned.test.documents","other-$i"))
                edit.putString(key(row),row.json().toString())
            }
            assertTrue(edit.commit())
            // Baseline API really enumerates one map per lookup and validates
            // all rows. Then exercise 100MiB / 64KiB digest-fence-equivalent
            // lookups through current(), with deterministic access counts.
            repeat(2){assertEquals(target,registry.list(owner).single{it.id==id})}
            assertEquals(2,enumerations)
            assertTrue(reads.isEmpty())
            enumerations=0
            repeat(1600){assertEquals(target.grant(),registry.current(owner,id))}
            assertEquals(0,enumerations)
            assertEquals(List(1600){requested},reads)
            assertEquals(foreignAccount.grant(),registry.current(owner.copy(account=foreignAccount.account),id))
            assertEquals(foreignDevice.grant(),registry.current(owner.copy(local=foreignDevice.local),id))
            assertNull(registry.current(owner.copy(local="f".repeat(64)),id))
            assertNull(registry.current(owner,"selected_share-with_separator_suffix"))
            assertEquals(target.grant(),registry.current(owner.copy(epoch="d".repeat(64)),id))
            // Exact record replaced by a different revision or withdrawn:
            // every lookup observes the current persisted record, not a cache.
            val next=target.copy(revision=2,writable=true)
            assertTrue(prefs.edit().putString(requested,next.json().toString()).commit())
            assertEquals(next.grant(),registry.current(owner,id))
            assertTrue(prefs.edit().remove(requested).commit())
            assertNull(registry.current(owner,id))
            assertTrue(prefs.edit().putString(requested,foreignDevice.json().toString()).commit())
            assertThrows(IllegalStateException::class.java){registry.current(owner,id)}
            assertTrue(prefs.edit().putString(requested,"{").commit())
            assertThrows(org.json.JSONException::class.java){registry.current(owner,id)}
            assertTrue(prefs.edit().putInt(requested,7).commit())
            assertThrows(ClassCastException::class.java){registry.current(owner,id)}
            // An unrelated invalid entry cannot authorize this lookup or
            // shadow the valid exact key. Whole-registry enumeration still
            // rejects malformed entries as before.
            assertTrue(prefs.edit().putString(requested,target.json().toString()).putString("unrelated_corrupt","{").commit())
            assertEquals(target.grant(),registry.current(owner,id))
            assertThrows(org.json.JSONException::class.java){registry.list(owner)}
            assertEquals(1,enumerations)
        }finally{prefs.edit().clear().commit()}
    }
    @Test fun broadGrantAvailabilityUsesOneFreshPermissionSnapshot(){
        val resolver=app.contentResolver
        val prefs=app.getSharedPreferences("linked-folder-grants",Application.MODE_PRIVATE)
        prefs.edit().clear().commit();resolver.persistedUriPermissions.clear()
        val registry=SafShareRegistry(app)
        val read=Intent.FLAG_GRANT_READ_URI_PERMISSION
        val write=Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        var snapshots=0
        val observed={snapshots++;resolver.persistedUriPermissions}
        try {
            val grants=(0 until 32).map{i->
                val tree=Docs.buildTreeDocumentUri("owned.test.documents","root-$i")
                val writable=i%2==0
                registry.add(owner,tree,"Root $i",writable,read or (if(writable)write else 0))
            }
            val rows=registry.list(owner)
            assertEquals(32,rows.size)
            assertEquals(rows,registry.availableShares(rows,observed))
            assertEquals(1,snapshots)
            // Actual Robolectric persisted grant list changes: original read
            // revoked, previously writable grant now only readable. A second
            // broad operation must observe both changes, not reuse a cache.
            val removed=grants[1]
            val downgraded=grants[0]
            resolver.persistedUriPermissions.removeAll{it.uri==removed.tree||it.uri==downgraded.tree}
            resolver.takePersistableUriPermission(downgraded.tree,read)
            val expected=rows.filter{it!=removed&&it!=downgraded}
            assertEquals(expected,rows.filter(registry::available))
            assertEquals(expected,registry.availableShares(rows,observed))
            assertEquals(2,snapshots)
            assertFalse(registry.available(removed))
            assertFalse(registry.available(downgraded))
            assertTrue(registry.available(grants[2]))
            assertEquals(emptyList<SafShareRegistry.Share>(),registry.availableShares(emptyList(),observed))
            assertEquals(2,snapshots)
            assertThrows(SecurityException::class.java){
                registry.availableShares(rows){throw SecurityException("Owned grant lookup unavailable")}
            }
            assertEquals(expected,registry.availableShares(rows,observed))
            assertEquals(3,snapshots)
        }finally{prefs.edit().clear().commit();resolver.persistedUriPermissions.clear()}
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
