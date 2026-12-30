// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import com.smallthingz.mysync.client.Identity
import org.json.JSONObject
import java.util.UUID

/** Pending explicit OS picker, never a grant. Restore exact identity
 * across Activity recreation, then verify current provider before add. */
internal data class SafShareSelection(val owner:Identity,val writable:Boolean){
    fun save()=Bundle().apply{
        putString("account",owner.account);putString("device",owner.local);putString("epoch",owner.epoch)
        putBoolean("write",writable)
    }
    companion object{
        fun restore(saved:Bundle?):SafShareSelection?=saved?.let{state->runCatching{
            require(state.keySet()==setOf("account","device","epoch","write"))
            SafShareSelection(Identity(requireNotNull(state.getString("account")),
                requireNotNull(state.getString("device")),requireNotNull(state.getString("epoch"))),
                state.get("write") as Boolean)
        }.getOrNull()}
    }
}

/** Only an explicit Android tree-picker result can add a share. The registry
 * is local to MyFM, account/device-bound and independent of provider epoch;
 * a later provider pass may serve the same deliberately reviewed share, but
 * no prior linked request can follow it across epoch changes. */
internal class SafShareRegistry(context:Context) {
    private val app=context.applicationContext
    private val resolver=app.contentResolver
    private val prefs=app.getSharedPreferences("linked-folder-grants",Context.MODE_PRIVATE)
    companion object { private val lock=Any() }
    internal data class Share(val account:String,val local:String,val id:String,val revision:Long,
        val tree:Uri,val label:String,val writable:Boolean) {
        fun grant()=SafHostGrant(account,id,revision,tree,writable)
        fun json()=JSONObject().put("account",account).put("local",local).put("id",id)
            .put("revision",revision).put("tree",tree.toString()).put("label",label).put("writable",writable)
    }
    // Account and local are fixed-width canonical 64-character hex identities;
    // the final share ID is the untouched remainder (including '_' or '-').
    private fun key(account:String,local:String,id:String)="${account}_${local}_${id}"
    private fun key(row:Share)=key(row.account,row.local,row.id)
    private fun parse(value:String):Share=JSONObject(value).let{
        Share(it.getString("account"),it.getString("local"),it.getString("id"),it.getLong("revision"),
            Uri.parse(it.getString("tree")),it.getString("label"),it.getBoolean("writable"))
            .also{row->row.grant();require(row.local.matches(Regex("[a-f0-9]{64}")))}
    }
    private fun all():List<Share> = prefs.all.map{(k,v)->parse(v as String).also{check(key(it)==k)}}
    fun list(owner:Identity):List<Share> = synchronized(lock){
        all().filter{it.account==owner.account&&it.local==owner.local}.sortedBy{it.label.lowercase()}
    }
    fun available(row:Share)=resolver.persistedUriPermissions.any{
        it.uri==row.tree&&it.isReadPermission&&(!row.writable||it.isWritePermission)
    }
    // One fresh OS permission snapshot for broad discovery only, not a
    // cached authority lease. Individual active hosts still recheck the
    // exact current grant revision and persisted OS permission on each fence.
    internal fun availableShares(rows:List<Share>,
        permissions:()->List<android.content.UriPermission> = {resolver.persistedUriPermissions}):List<Share> {
        if(rows.isEmpty())return emptyList()
        val readable=HashSet<Uri>()
        val writable=HashSet<Uri>()
        for(permission in permissions()){
            if(permission.isReadPermission){
                readable.add(permission.uri)
                if(permission.isWritePermission)writable.add(permission.uri)
            }
        }
        return rows.filter{it.tree in (if(it.writable)writable else readable)}
    }
    fun current(owner:Identity,id:String):SafHostGrant? = synchronized(lock){
        // Read and validate only the exact record on every authority fence.
        // The host independently rechecks the persisted Android URI permission;
        // neither the record nor that permission is cached here.
        val requested=key(owner.account,owner.local,id)
        prefs.getString(requested,null)?.let(::parse)?.let{row->
            check(key(row)==requested&&row.account==owner.account&&row.local==owner.local&&row.id==id)
            row.grant()
        }
    }
    fun add(owner:Identity,tree:Uri,label:String,writable:Boolean,returnedFlags:Int):Share = synchronized(lock){
        val flags=Intent.FLAG_GRANT_READ_URI_PERMISSION or if(writable)Intent.FLAG_GRANT_WRITE_URI_PERMISSION else 0
        require(returnedFlags and flags==flags) {
            "The selected folder did not grant the requested access"
        }
        require(label.isNotBlank()&&label.length<=255&&label.none(Char::isISOControl))
        val rows=all()
        val previous=rows.singleOrNull{it.account==owner.account&&it.local==owner.local&&it.tree==tree}
        val row=Share(owner.account,owner.local,previous?.id?:UUID.randomUUID().toString(),
            if(previous==null)1 else if(previous.writable==writable&&previous.label==label)previous.revision else Math.addExact(previous.revision,1),
            tree,label,writable)
        row.grant()
        val before=resolver.persistedUriPermissions.singleOrNull{it.uri==tree}
        val oldFlags=(if(before?.isReadPermission==true)Intent.FLAG_GRANT_READ_URI_PERMISSION else 0) or
            (if(before?.isWritePermission==true)Intent.FLAG_GRANT_WRITE_URI_PERMISSION else 0)
        val needed=flags and oldFlags.inv()
        if(needed!=0)resolver.takePersistableUriPermission(tree,needed)
        try {
            check(resolver.persistedUriPermissions.any{it.uri==tree&&it.isReadPermission&&(!writable||it.isWritePermission)}) {
                "Folder grant unavailable"
            }
            if(previous!=row)check(prefs.edit().putString(key(row),row.json().toString()).commit()) {
                "Cannot save folder share"
            }
        }catch(failure:Exception){
            if(needed!=0)runCatching{resolver.releasePersistableUriPermission(tree,needed)}
            throw failure
        }
        // Do not revoke OS grants here: MyFM's existing local AndroidFolders
        // reader may independently use this exact URI. Remote grant revision,
        // not the OS permission alone, decides the remote authority.
        row
    }
    fun remove(owner:Identity,row:Share)=synchronized(lock){
        require(row.account==owner.account&&row.local==owner.local)
        check(prefs.getString(key(row),null)?.let(::parse)==row) { "Folder share changed; refresh" }
        check(prefs.edit().remove(key(row)).commit()) { "Cannot remove folder share" }
        // Never release another local reader's persisted URI grant.
    }
}
