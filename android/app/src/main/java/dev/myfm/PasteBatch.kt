package dev.myfm

import java.io.IOException
import java.util.concurrent.CancellationException

/** One admitted clipboard snapshot. Only successful entries are consumed on partial failure. */
internal class PasteBatch<T>(private val clips: List<T>, private val verb: String) {
    init { require(clips.isNotEmpty()) }
    private var completed = 0

    fun run(paste: (T) -> Unit) {
        try {
            for (clip in clips) {
                paste(clip)
                completed++
            }
        } catch (e: Exception) {
            if (e is CancellationException || clips.size == 1) throw e
            throw IOException("$verb $completed of ${clips.size}: ${e.message ?: "Operation failed"}",e)
        }
    }

    fun remaining(moving: Boolean): List<T>? = when {
        completed == 0 -> clips
        completed < clips.size -> clips.drop(completed)
        moving -> null
        else -> clips
    }
}
