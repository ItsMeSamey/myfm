// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.content.Context
import android.net.Uri
import android.os.CancellationSignal
import android.provider.DocumentsContract
import com.smallthingz.mysync.client.Call
import com.smallthingz.mysync.client.FolderOutcome
import com.smallthingz.mysync.client.Identity
import com.smallthingz.mysync.client.LinkedFolderClient
import com.smallthingz.mysync.client.MySyncClient
import com.smallthingz.mysync.client.ProviderTrust
import com.smallthingz.mysync.client.Result
import com.smallthingz.mysync.client.verifyHostCaller
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.util.concurrent.ExecutionException

internal const val BLOCK = 256*1024
private val trust=ProviderTrust("com.smallthingz.centeral",
    "3866bc43d3dd58bc0cfa9c716a93aaa6f34abdfaa7315a3b924079397d1decfe")

/** The linked tree is a capability presentation bound to the exact service
 * account, local installation and provider epoch. Old bare-account tree IDs
 * never silently retarget to a successor or current login. */
internal fun linkedTreeId(identity:Identity)="devices_${identity.account}_${identity.local}_${identity.epoch}"
internal fun linkedTreeIdentity(uri:Uri):Identity {
    require(uri.scheme=="content" && DocumentsContract.isTreeUri(uri))
    val tree=DocumentsContract.getTreeDocumentId(uri)
    val parts=tree.split('_')
    require(parts.size==4 && parts[0]=="devices") { "Refresh the linked device after updating MySync" }
    return Identity(parts[1],parts[2],parts[3]).also { require(linkedTreeId(it)==tree) }
}
internal fun devicesTree(context:Context,signal:CancellationSignal?=null):Uri=
    DocumentsContract.buildTreeDocumentUri(context.packageName+".centeral",linkedTreeId(inspectLinkedIdentity(context,signal)))

/** A retired typed owner cannot be retried by reusing its old tree URI. */
internal sealed class LinkedIdentityChanged(message:String):IOException(message) {
    class Account:LinkedIdentityChanged("MySync account or device changed; choose a current device")
    class Provider:LinkedIdentityChanged("MySync restarted; choose a current device")
}
internal fun requireCurrentLinkedOwner(expected:Identity,observed:Identity) {
    if(expected.account!=observed.account || expected.local!=observed.local)throw LinkedIdentityChanged.Account()
    if(expected.epoch!=observed.epoch)throw LinkedIdentityChanged.Provider()
}

internal fun <T> awaitLinked(call:Call<T>,signal:CancellationSignal?=null,discard:((T)->Unit)?=null):T {
    signal?.setOnCancelListener { call.cancel() }
    try {
        val result=try { call.completion.toCompletableFuture().get() }
        catch(e:InterruptedException){call.cancel();Thread.currentThread().interrupt();throw IOException("Linked operation interrupted",e)}
        catch(e:ExecutionException){throw IOException("Linked service operation failed",e.cause)}
        if(signal?.isCanceled==true){
            if(result is Result.Ok)discard?.invoke(result.value)
            signal.throwIfCanceled()
        }
        return when(result){
            is Result.Ok->result.value
            Result.AccountChanged->throw LinkedIdentityChanged.Account()
            Result.OwnerChanged->throw LinkedIdentityChanged.Provider()
            Result.Unavailable->throw IOException("MySync service unavailable")
            Result.Rejected->throw IOException("MySync refused the linked operation")
            Result.Unknown->throw IOException("Linked operation outcome unknown; inspect before retrying")
            Result.Cancelled->throw IOException("Linked operation cancelled")
            Result.TimedOut->throw IOException("Linked operation timed out before admission")
            Result.Absent->throw IOException("Linked operation receipt absent")
        }
    } finally { signal?.setOnCancelListener(null) }
}
internal fun inspectLinkedIdentity(context:Context,signal:CancellationSignal?=null)=awaitLinked(MySyncClient.inspect(context,trust),signal)
internal fun verifyLinkedHostCaller(context:Context,uid:Int)=trust.verifyHostCaller(context,uid)
internal fun openLinkedFolderHost(context:Context,demand:com.smallthingz.mysync.client.LinkedHostBinding.Demand)=
    com.smallthingz.mysync.client.LinkedFolderHostSession.open(context,trust,demand.owner,demand.token)
internal fun exactLinkedIdentity(expected:Identity,observed:Identity) {
    check(expected.account==observed.account && expected.local==observed.local) { "MySync account or device changed; refresh linked devices" }
    check(expected.epoch==observed.epoch) { "MySync provider restarted; refresh linked devices" }
}

internal interface Folders {
    fun account(signal:CancellationSignal?=null):String
    fun bind(uri:Uri):Folders
    fun list(id:String?,signal:CancellationSignal?=null):JSONArray
    // A root operation must validate the original account. Backends without
    // the typed, owner-confirmed mode8 exchange retain the explicit check.
    fun roots(expectedAccount:String,signal:CancellationSignal?=null):JSONArray =
        checkedRoots(expectedAccount,signal)
    fun stat(id:String,signal:CancellationSignal?=null):JSONObject
    fun read(id:String,offset:Long,length:Int,signal:CancellationSignal?):ByteArray
    fun write(id:String,offset:Long,bytes:ByteArray):Int
    fun digest(id:String,size:Long,version:String,signal:CancellationSignal?=null):String =
        throw UnsupportedOperationException("Remote digest unavailable")
    fun thumbnail(id:String,version:String,signal:CancellationSignal?):ByteArray =
        throw UnsupportedOperationException("Remote thumbnail unavailable")
    fun change(op:String,id:String,fields:JSONObject.()->Unit={}):JSONObject
}

internal fun Folders.checkedRoots(expectedAccount:String,signal:CancellationSignal?):JSONArray {
    signal?.throwIfCanceled()
    require(account(signal)==expectedAccount)
    signal?.throwIfCanceled()
    return list(null,signal)
}

internal class Centeral(private val context:Context,private val identity:Identity?=null):Folders {
    private fun client()=LinkedFolderClient(context.applicationContext,requireNotNull(identity) {
        "Refresh linked devices before performing an operation"
    },trust)
    override fun bind(uri:Uri):Folders {
        require(uri.authority==context.packageName+".centeral")
        return Centeral(context,linkedTreeIdentity(uri))
    }
    override fun account(signal:CancellationSignal?):String {
        val expected=requireNotNull(identity)
        requireCurrentLinkedOwner(expected,inspectLinkedIdentity(context,signal))
        return expected.account
    }
    private fun outcome(call:Call<FolderOutcome>,signal:CancellationSignal?=null):FolderOutcome {
        val result=awaitLinked(call,signal)
        if(result is FolderOutcome.Failed)throw IOException(
            if(result.uncertain) "Linked operation outcome unknown: ${result.message}. Inspect before retrying." else result.message)
        return result
    }
    override fun roots(expectedAccount:String,signal:CancellationSignal?):JSONArray {
        signal?.throwIfCanceled()
        require(requireNotNull(identity).account==expectedAccount)
        // LinkedFolderClient.roots confirms the complete original account,
        // local installation and epoch on its own mode8 socket before effect.
        // A second identity-only IPC cannot strengthen that live fence.
        return list(null,signal)
    }
    override fun list(id:String?,signal:CancellationSignal?):JSONArray {
        signal?.throwIfCanceled()
        return (outcome(if(id==null)client().roots() else client().list(id),signal) as FolderOutcome.Rows).rows
    }
    override fun stat(id:String,signal:CancellationSignal?):JSONObject {
        signal?.throwIfCanceled()
        return (outcome(client().stat(id),signal) as FolderOutcome.Entry).row
    }
    override fun read(id:String,offset:Long,length:Int,signal:CancellationSignal?):ByteArray {
        signal?.throwIfCanceled()
        return (outcome(client().read(id,offset,length),signal) as FolderOutcome.Bytes).bytes
    }
    override fun write(id:String,offset:Long,bytes:ByteArray):Int=
        (outcome(client().write(id,offset,bytes)) as FolderOutcome.Written).count
    override fun digest(id:String,size:Long,version:String,signal:CancellationSignal?):String {
        signal?.throwIfCanceled()
        return (outcome(client().digest(id,size,version),signal) as FolderOutcome.Digest).sha256
    }
    override fun thumbnail(id:String,version:String,signal:CancellationSignal?):ByteArray {
        signal?.throwIfCanceled()
        return (outcome(client().thumbnail(id,version),signal) as FolderOutcome.Thumbnail).bytes
    }
    override fun change(op:String,id:String,fields:JSONObject.()->Unit):JSONObject {
        val args=JSONObject().apply(fields)
        val c=client()
        val call=when(op){
            "create"->c.create(id,args.getString("name"),args.getString("mime"))
            "rename"->c.rename(id,args.getString("name"))
            "truncate"->c.truncate(id,args.getLong("size"))
            "delete"->c.delete(id)
            "trash"->c.trash(id)
            "restore"->c.restore(id)
            "mount"->c.mount(id)
            "unmount"->c.unmount(id)
            else->error("Unsupported linked operation")
        }
        return when(val result=outcome(call)){
            FolderOutcome.Applied->JSONObject().put("ok",true)
            is FolderOutcome.Entry->result.row
            is FolderOutcome.Partition->JSONObject().put("ok",true).put("id",result.id)
            else->throw IOException("Unexpected linked operation receipt")
        }
    }
}
