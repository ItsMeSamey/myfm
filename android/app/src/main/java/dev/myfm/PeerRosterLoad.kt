package dev.myfm

import android.os.CancellationSignal
import kotlinx.coroutines.*

/** Main-thread owner of one exact roster read. Automatic refresh coalesces;
 * explicit refresh or lifecycle retirement cancels the original signal. */
internal class PeerRosterLoad<T>(private val scope: CoroutineScope) {
    private class Request {
        val signal=CancellationSignal()
        lateinit var job:Job
    }
    private var current:Request?=null
    val job:Job? get()=current?.job

    fun refresh(force:Boolean,read:(CancellationSignal)->T,publish:(Result<T>)->Unit):Job {
        val previous=current
        if(!force && previous?.job?.isActive==true)return previous.job
        retire()
        val original=Request()
        current=original
        original.job=scope.launch(start=CoroutineStart.LAZY) {
            try {
                val result=try {
                    Result.success(withContext(Dispatchers.IO) {
                        original.signal.throwIfCanceled()
                        read(original.signal).also { original.signal.throwIfCanceled() }
                    })
                } catch(cancelled:CancellationException){throw cancelled}
                  catch(failure:Exception){Result.failure(failure)}
                if(current===original && !original.signal.isCanceled)publish(result)
            } finally {
                if(current===original)current=null
            }
        }
        original.job.start()
        return original.job
    }

    fun retire() {
        val original=current ?: return
        current=null
        original.job.cancel()
        original.signal.cancel()
    }
}
