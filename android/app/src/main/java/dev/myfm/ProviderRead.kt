package dev.myfm

import android.os.CancellationSignal
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlin.coroutines.EmptyCoroutineContext

// CancellationSignal.cancel runs provider listeners and Binder calls inline.
// Retire ownership synchronously, then deliver cancellation independently of
// the activity's lifetime and of any saturated listing or decoder lanes.
private val cancellations = Dispatchers.IO.limitedParallelism(4)

internal fun CancellationSignal.cancelProvider() {
    cancellations.dispatch(EmptyCoroutineContext) { cancel() }
}

/** A single read with one owner. Shared reads retain their last-waiter rule. */
internal suspend fun <T> providerRead(read: (CancellationSignal) -> T): T =
    suspendCancellableCoroutine { waiter ->
        val signal = CancellationSignal()
        waiter.invokeOnCancellation { signal.cancelProvider() }
        Dispatchers.IO.dispatch(waiter.context) {
            if (waiter.isActive) waiter.resumeWith(runCatching { read(signal) })
        }
    }
