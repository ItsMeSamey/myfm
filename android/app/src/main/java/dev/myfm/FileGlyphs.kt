package dev.myfm

import android.content.Context
import android.graphics.drawable.Drawable
import java.io.File
import smallthingz.ui.components.NativeColorScheme
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import smallthingz.ui.icons.MaterialRoundedIconDrawable

internal fun fileGlyph(context: Context, colors: NativeColorScheme, file: File, directory: Boolean): Drawable {
    fun icon(glyph: Icon, tint: Int) = MaterialRoundedIconDrawable(glyph, context.resources.displayMetrics.density, tint)
    fun vector(id: Int, tint: Int) = context.getDrawable(id)!!.mutate().apply { setTint(tint) }

    if (directory) return icon(Icon.Folder, colors.primary)
    when (file.extension.lowercase()) {
        "apk", "apks", "apkm", "xapk", "aab" -> return icon(Icon.Devices, colors.tertiary)
        "pdf" -> return vector(R.drawable.document, colors.error)
    }
    if (Archives.supports(file)) return vector(smallthingz.ui.R.drawable.ic_archive, colors.secondary)
    return when (Preview.mime(file).substringBefore('/')) {
        "image" -> vector(R.drawable.photo, colors.tertiary)
        "video" -> icon(Icon.PlayArrow, colors.primary)
        "audio" -> icon(Icon.AudioFile, colors.tertiary)
        "text" -> icon(Icon.FormatListBulleted, colors.secondary)
        else -> icon(Icon.ContentCopy, colors.onSurfaceVariant)
    }
}
