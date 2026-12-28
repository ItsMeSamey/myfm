package dev.myfm

import android.content.Context
import android.graphics.drawable.Drawable
import java.io.File
import smallthingz.ui.components.NativeColorScheme


// Centeral exposes the peer name but no hardware type.
private val mobile = Regex("android|phone|pixel|galaxy|tablet|oneplus|redmi|xiaomi|poco|samsung")
private val computer = Regex("desktop|laptop|linux|windows|macbook|thinkpad|workstation|archlinux|ubuntu|debian|fedora|\\bpc\\b")

internal fun peerIcon(name: String): Int {
    val label = name.lowercase()
    return when {
        mobile.containsMatchIn(label) -> R.drawable.mdi_cellphone
        computer.containsMatchIn(label) -> R.drawable.mdi_monitor
        else -> R.drawable.mdi_devices
    }
}

internal fun folderIcon(name: String) = when (name.lowercase()) {
    "android", "system" -> R.drawable.mdi_folder_cog
    "download", "downloads" -> R.drawable.mdi_folder_download
    "dcim", "camera" -> R.drawable.mdi_folder_image
    "pictures", "screenshots", "images", "photos" -> R.drawable.mdi_folder_multiple_image
    "music", "podcasts", "audio", "ringtones", "recordings", "notifications", "alarms", "audiobooks" -> R.drawable.mdi_folder_music
    "video", "videos", "movies" -> R.drawable.mdi_folder_play
    "documents", "books", "docs" -> R.drawable.mdi_folder_text
    "archives", "compressed", "zip" -> R.drawable.mdi_folder_zip
    "mysync", "sync" -> R.drawable.mdi_folder_sync
    "backup", "backups" -> R.drawable.mdi_folder_clock
    "shared", "network" -> R.drawable.mdi_folder_network
    "private", "secure" -> R.drawable.mdi_folder_lock
    "favorites", "favourites" -> R.drawable.mdi_folder_star
    "uploads" -> R.drawable.mdi_folder_upload
    "home" -> R.drawable.mdi_folder_home
    "users" -> R.drawable.mdi_folder_account
    else -> if (name.startsWith('.')) R.drawable.mdi_folder_hidden else R.drawable.mdi_folder
}

internal fun fileGlyph(context: Context, colors: NativeColorScheme, file: File, directory: Boolean): Drawable {
    fun vector(id: Int, tint: Int) = context.getDrawable(id)!!.mutate().apply { setTint(tint) }
    if (directory) return vector(folderIcon(file.name),colors.primary)
    when (file.extension.lowercase()) {
        "apk", "apks", "apkm", "xapk", "aab" -> return vector(R.drawable.mdi_package_variant,colors.tertiary)
        "pdf" -> return vector(R.drawable.mdi_file_pdf_box,colors.tertiary)
        "doc", "docx", "odt" -> return vector(R.drawable.mdi_file_word,colors.secondary)
        "xls", "xlsx", "ods", "csv" -> return vector(R.drawable.mdi_file_excel,colors.secondary)
        "ppt", "pptx", "odp" -> return vector(R.drawable.mdi_file_powerpoint,colors.secondary)
        "xml", "kt", "rs", "json", "py", "js", "sh", "cpp", "java" -> return vector(R.drawable.mdi_file_code,colors.secondary)
    }
    if (Archives.supports(file)) return vector(R.drawable.mdi_zip_box,colors.secondary)
    return when (Preview.mime(file).substringBefore('/')) {
        "image" -> vector(R.drawable.mdi_file_image,colors.tertiary)
        "video" -> vector(R.drawable.mdi_file_video,colors.primary)
        "audio" -> vector(R.drawable.mdi_file_music,colors.tertiary)
        "text" -> vector(R.drawable.mdi_file_document,colors.secondary)
        else -> vector(R.drawable.mdi_file,colors.onSurfaceVariant)
    }
}
