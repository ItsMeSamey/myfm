package dev.myfm

import androidx.activity.BackEventCompat
import androidx.activity.OnBackPressedCallback
import smallthingz.ui.components.NativePageTransition.Panels
import smallthingz.ui.components.NativePageTransition.PredictiveSettlement.REMAINING_PROGRESS

internal class BackMotion(val seek: (Float) -> Unit, val finish: (Boolean) -> Unit)

internal fun Panels.backMotion(cancelled: () -> Unit = {}) = BackMotion(::seekPreview) { commit ->
    if (commit) commitPreview(REMAINING_PROGRESS) else cancelPreview(REMAINING_PROGRESS,cancelled)
}

internal class BackNavigation(private val start: () -> BackMotion?, private val fallback: () -> Unit) :
    OnBackPressedCallback(true) {
    private var motion: BackMotion? = null
    override fun handleOnBackStarted(backEvent: BackEventCompat) {
        motion = start()
        handleOnBackProgressed(backEvent)
    }
    override fun handleOnBackProgressed(backEvent: BackEventCompat) {
        motion?.seek?.invoke(backEvent.progress)
    }
    override fun handleOnBackCancelled() {
        motion?.finish?.invoke(false)
        motion = null
    }
    override fun handleOnBackPressed() {
        val previous = motion
        motion = null
        if (previous == null) fallback() else previous.finish(true)
    }
}
