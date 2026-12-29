// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.content.Context
import android.os.CancellationSignal
import android.os.OperationCanceledException
import com.smallthingz.mysync.client.FolderHostEvent
import com.smallthingz.mysync.client.FolderHostOpen
import com.smallthingz.mysync.client.FolderHostSettlement
import com.smallthingz.mysync.client.LinkedHostBinding
import com.smallthingz.mysync.client.LinkedFolderHostSession
import org.json.JSONObject
import java.io.IOException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

internal class HostClaimFailure(val uncertain:Boolean,message:String):IOException(message)

/** Cancellable process owner for one native mode9 host. Not registered as
 * an Android service until genuine MySync demand/FGS owner admission exists.
 * Idle next() blocks on original socket; no polling or relay socket/CLI. */
internal class LinkedFolderHostPump private constructor(
    context:Context, private val demand:LinkedHostBinding.Demand, private val originalOwnerLive:()->Boolean,
    private val onClaimed:(LinkedFolderHostPump)->Unit, private val onEnded:(LinkedFolderHostPump,Throwable?)->Unit,
):AutoCloseable {
    private val app=context.applicationContext
    private val stopped=AtomicBoolean(false)
    private val signal=CancellationSignal()
    private val retained=AtomicReference<LinkedFolderHostSession?>(null)
    @Volatile private var failure:Throwable?=null
    private val worker=Thread(::run,"MyFM-linked-folder-host")
    companion object {
        fun launch(context:Context,demand:LinkedHostBinding.Demand,originalOwnerLive:()->Boolean,
            retain:(LinkedFolderHostPump)->Unit,onClaimed:(LinkedFolderHostPump)->Unit,onEnded:(LinkedFolderHostPump,Throwable?)->Unit):LinkedFolderHostPump {
            val pump=LinkedFolderHostPump(context,demand,originalOwnerLive,onClaimed,onEnded)
            retain(pump)
            try{pump.worker.start()}catch(failure:Throwable){pump.failure=failure;pump.close();throw failure}
            return pump
        }
    }
    private fun live()=!stopped.get()&&originalOwnerLive()
    private fun requireLive(){signal.throwIfCanceled();check(live()){"Original MySync host owner changed"}}
    private fun run(){
        try {
            requireLive()
            val opened=awaitLinked(openLinkedFolderHost(app,demand),signal){ discarded ->
                if(discarded is FolderHostOpen.Opened)discarded.session.close()
            }
            val session=when(opened){
                is FolderHostOpen.Opened->opened.session
                is FolderHostOpen.Failed->throw HostClaimFailure(opened.uncertain,opened.message)
            }
            check(retained.compareAndSet(null,session))
            requireLive()
            onClaimed(this)
            val folders=SafFolderHostRegistry(app.contentResolver,SafShareRegistry(app),demand.owner,::live)
            while(live()){
                val event=awaitLinked(session.next(),signal)
                if(event is FolderHostEvent.Retired)throw IOException(event.reason)
                val original=(event as FolderHostEvent.Request).request
                requireLive()
                val reply=try{folders.answer(original.operation(),original.raw,signal)}
                catch(cancelled:OperationCanceledException){throw cancelled}
                catch(problem:Exception){
                    // Only bounded same-account grant/operation error; no
                    // stack trace or external provider credential payload.
                    val code=when(problem){
                        is SafHostThumbnailFailure->problem.code
                        is android.system.ErrnoException->"File operation failed: ${android.system.Os.strerror(problem.errno)}"
                        is SecurityException->"Selected document provider denied access"
                        else->problem.message?.takeIf{it.isNotBlank()&&it.length<=512&&it.none(Char::isISOControl)}
                            ?: "Linked host operation failed: ${problem.javaClass.simpleName}"
                    }
                    SafHostReply(JSONObject().put("error",code))
                }
                requireLive()
                when(awaitLinked(session.reply(original,reply.result,reply.raw),signal)){
                    FolderHostSettlement.Sent->Unit
                    // Original result delivery is uncertain. Never rerun the
                    // local operation; native already retired that peer route.
                    is FolderHostSettlement.Unknown->Unit
                }
            }
        }catch(problem:Exception){if(!stopped.get())failure=problem}
        finally{retained.getAndSet(null)?.close();onEnded(this,failure)}
    }
    override fun close(){
        if(stopped.compareAndSet(false,true)){signal.cancel();retained.getAndSet(null)?.close()}
    }
    fun awaitJoined(timeoutMillis:Long):Boolean {
        require(timeoutMillis in 0..60_000&&Thread.currentThread()!==worker)
        if(worker.state!=Thread.State.NEW&&worker.isAlive&&timeoutMillis>0)worker.join(timeoutMillis)
        return !worker.isAlive
    }
    fun failure()=failure
}
