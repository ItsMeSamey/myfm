// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.app.Service
import android.content.Intent
import android.os.CancellationSignal
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.Message
import android.os.Messenger
import com.smallthingz.mysync.client.LinkedHostBinding as Wire
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference

/** Cold start is a genuine explicit service bind from MySync's verified
 * foreground owner, not an exported command Intent or background Activity.
 * Manifest registration remains held until native demand event+grant tests.
 * No worker/pump lives after its original binding ends. */
class LinkedFolderHostService:Service(){
    private val bound=AtomicBoolean(false)
    private val destroyed=AtomicBoolean(false)
    private val generation=AtomicLong(0)
    private val current=AtomicReference<Lease?>(null)
    private lateinit var thread:HandlerThread
    private lateinit var handler:Handler
    private lateinit var messenger:Messenger
    private class Lease(val ownerGeneration:Long,val uid:Int,val demand:Wire.Demand,val reply:Messenger){
        val startup=CancellationSignal()
        val cancelled=AtomicBoolean(false)
        @Volatile var pump:LinkedFolderHostPump?=null
        @Volatile var claimed=false
        var death:IBinder.DeathRecipient?=null
        fun stop(){cancelled.set(true);startup.cancel();pump?.close()}
    }
    override fun onCreate(){
        super.onCreate()
        thread=HandlerThread("MyFM-link-demand").apply{start()}
        handler=Handler(thread.looper){receive(it);true}
        messenger=Messenger(handler)
    }
    override fun onBind(intent:Intent?):IBinder{
        generation.incrementAndGet();bound.set(true)
        return messenger.binder
    }
    override fun onUnbind(intent:Intent?):Boolean{
        dropBinding()
        return false
    }
    override fun onDestroy(){
        destroyed.set(true)
        dropBinding()
        handler.post { thread.quitSafely() }
        super.onDestroy()
    }
    private fun dropBinding(){
        bound.set(false);generation.incrementAndGet()
        val original=current.get()?:return
        original.stop()
        handler.post{retire(original,false)}
    }
    private fun live(lease:Lease)=bound.get()&&!destroyed.get()&&!lease.cancelled.get()&&
        generation.get()==lease.ownerGeneration&&current.get()===lease
    private fun clear(lease:Lease){
        if(current.compareAndSet(lease,null)){
            lease.death?.let{runCatching{lease.reply.binder.unlinkToDeath(it,0)}}
            lease.death=null
        }
    }
    private fun emit(reply:Messenger,demand:Wire.Demand,state:Wire.State,reason:String?=null){
        runCatching{reply.send(Wire.result(demand,state,reason))}
    }
    private fun reason(error:Throwable?):String=
        error?.message?.takeIf{it.isNotBlank()&&it.length<=512&&it.none(Char::isISOControl)}
            ?: "Original linked host operation unavailable"
    private fun receive(message:Message){
        // Android Messenger sets sendingUid from Binder on its own entry.
        // Never start a host from caller fields or even an explicit bind.
        val uid=message.sendingUid
        if(!bound.get()||destroyed.get()||!verifyLinkedHostCaller(this,uid))return
        val command=try{Wire.command(message)}catch(_:Exception){return}
        if(command.start)start(command,uid)
        else{
            val original=current.get()
            if(original==null||original.uid!=uid||original.demand!=command.demand){
                emit(command.reply,command.demand,Wire.State.Refused,"Original linked host demand changed")
                return
            }
            original.stop()
            if(joined(original)){
                clear(original)
                emit(command.reply,command.demand,Wire.State.Retired)
            }else emit(command.reply,command.demand,Wire.State.Unknown,"Original host work is still retiring")
        }
    }
    private fun start(command:Wire.Command,uid:Int){
        val lease=Lease(generation.get(),uid,command.demand,command.reply)
        if(!current.compareAndSet(null,lease)){
            val original=current.get()
            if(original?.demand==command.demand&&original.uid==uid&&original.claimed&&live(original))
                emit(command.reply,command.demand,Wire.State.Claimed)
            else emit(command.reply,command.demand,Wire.State.Refused,"Original linked host is already owned")
            return
        }
        try {
            check(live(lease)){"Original MyFM binding changed"}
            val death=IBinder.DeathRecipient {
                if(current.get()===lease){lease.stop();handler.post{retire(lease,false)}}
            }
            lease.reply.binder.linkToDeath(death,0);lease.death=death
            exactLinkedIdentity(lease.demand.owner,inspectLinkedIdentity(this,lease.startup))
            check(live(lease)&&verifyLinkedHostCaller(this,uid)){"Original MySync caller changed"}
            val registry=SafShareRegistry(this)
            if(registry.availableShares(registry.list(lease.demand.owner)).isEmpty()){
                if(live(lease))emit(lease.reply,lease.demand,Wire.State.NoGrants,"No folders are shared on this device")
                clear(lease);return
            }
            LinkedFolderHostPump.launch(this,lease.demand,{live(lease)},
                retain={lease.pump=it},
                onClaimed={pump->handler.post{
                    if(current.get()===lease&&lease.pump===pump&&live(lease)&&verifyLinkedHostCaller(this,uid)){
                        lease.claimed=true
                        emit(lease.reply,lease.demand,Wire.State.Claimed)
                    }else pump.close()
                }},
                onEnded={pump,error->handler.post{
                    if(lease.pump===pump&&current.get()===lease){
                        if(joined(lease)){
                            clear(lease)
                            if(!lease.cancelled.get()){
                                if(error!=null){
                                    val state=if(!lease.claimed&&error is HostClaimFailure&&!error.uncertain)Wire.State.Refused else Wire.State.Unknown
                                    emit(lease.reply,lease.demand,state,reason(error))
                                }
                                else emit(lease.reply,lease.demand,Wire.State.Retired)
                            }
                        }else emit(lease.reply,lease.demand,Wire.State.Unknown,"Original host work is still retiring")
                    }
                }})
        }catch(error:Exception){
            lease.stop()
            if(joined(lease))clear(lease)
            if(bound.get()&&!destroyed.get()&&generation.get()==lease.ownerGeneration)
                emit(lease.reply,lease.demand,Wire.State.Refused,reason(error))
        }
    }
    private fun joined(lease:Lease)=lease.pump?.awaitJoined(5_000)?:true
    private fun retire(lease:Lease,reply:Boolean){
        lease.stop()
        if(joined(lease)){
            clear(lease)
            if(reply)emit(lease.reply,lease.demand,Wire.State.Retired)
        }else if(reply)emit(lease.reply,lease.demand,Wire.State.Unknown,"Original host work is still retiring")
    }
}
