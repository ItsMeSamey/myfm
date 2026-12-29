// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.content.ContentResolver
import android.os.CancellationSignal
import com.smallthingz.mysync.client.Identity
import org.json.JSONArray
import org.json.JSONObject

/** One original mode9 host lifetime. New root bindings are created only on
 * an explicit fresh roots request; existing opaque IDs never retarget. */
internal class SafFolderHostRegistry(private val resolver:ContentResolver,
    private val shares:SafShareRegistry,private val owner:Identity,private val ownerLive:()->Boolean) {
    private data class Host(val grant:SafHostGrant,val adapter:SafFolderHost)
    private val active=linkedMapOf<String,Host>()
    fun answer(q:JSONObject,raw:ByteArray,signal:CancellationSignal?):SafHostReply {
        check(ownerLive()) { "Original MySync host owner changed" }
        signal?.throwIfCanceled()
        val response=if(q.opt("op")=="roots") {
            require(q.length()==1&&raw.isEmpty())
            val current=shares.list(owner).filter(shares::available)
            val wanted=current.associateBy{it.id}
            active.entries.removeAll{(id,host)->wanted[id]?.grant()!=host.grant}
            val rows=JSONArray()
            for(row in current) {
                val grant=row.grant()
                val host=active.getOrPut(row.id){
                    Host(grant,SafFolderHost(resolver,grant){
                        if(ownerLive())shares.current(owner,row.id) else null
                    })
                }
                val reply=host.adapter.answer(q,raw,signal).result as JSONArray
                for(i in 0 until reply.length())rows.put(reply.getJSONObject(i))
            }
            require(rows.length()<=1024) { "Too many linked folder roots" }
            SafHostReply(rows)
        } else {
            val id=q.getString("id")
            val host=active.values.singleOrNull{it.adapter.owns(id)}?:error("Unknown folder handle; refresh")
            host.adapter.answer(q,raw,signal)
        }
        check(ownerLive()) { "Original MySync host owner changed" }
        signal?.throwIfCanceled()
        return response
    }
}
