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

// A provider's specific MIME takes precedence over a misleading name. ZIP,
// OLE and plain/octet-stream are containers or generic labels, not office
// subtypes; retain useful filename detail in those cases. No file I/O is
// needed to classify either a local row or a remote metadata-only row.
private val ebookMimes = setOf("application/epub+zip", "application/x-mobipocket-ebook", "application/vnd.amazon.ebook")
private val codeMimes = setOf("application/json", "application/xml", "text/xml", "application/javascript", "text/javascript",
    "application/x-sh", "text/x-shellscript")
private val archiveMimes = setOf("application/zip", "application/x-zip-compressed", "application/x-7z-compressed",
    "application/x-rar-compressed", "application/vnd.rar", "application/x-tar", "application/gzip",
    "application/x-gzip", "application/x-bzip2", "application/x-xz", "application/zstd")

private fun mimeIcon(type: String): Int? = when {
    type == "application/pdf" -> R.drawable.mdi_file_pdf_box
    type == "application/vnd.android.package-archive" -> R.drawable.mdi_package_variant
    type == "application/msword" || type == "application/rtf" || type == "text/rtf" ||
        type.startsWith("application/vnd.ms-word") ||
        type.startsWith("application/vnd.openxmlformats-officedocument.wordprocessingml.") ||
        type.startsWith("application/vnd.oasis.opendocument.text") -> R.drawable.mdi_file_word
    type == "text/csv" || type == "text/tab-separated-values" ||
        type.startsWith("application/vnd.ms-excel") ||
        type.startsWith("application/vnd.openxmlformats-officedocument.spreadsheetml.") ||
        type.startsWith("application/vnd.oasis.opendocument.spreadsheet") -> R.drawable.mdi_file_excel
    type.startsWith("application/vnd.ms-powerpoint") ||
        type.startsWith("application/vnd.openxmlformats-officedocument.presentationml.") ||
        type.startsWith("application/vnd.oasis.opendocument.presentation") -> R.drawable.mdi_file_powerpoint
    type in ebookMimes -> R.drawable.mdi_file_document
    type in codeMimes -> R.drawable.mdi_file_code
    type in archiveMimes -> R.drawable.mdi_zip_box
    type.startsWith("image/") -> R.drawable.mdi_file_image
    type.startsWith("video/") -> R.drawable.mdi_file_video
    type.startsWith("audio/") -> R.drawable.mdi_file_music
    type.startsWith("text/") -> R.drawable.mdi_file_document
    else -> null
}

private fun extensionIcon(ext: String): Int? = when (ext) {
    "apk", "apks", "apkm", "xapk", "aab" -> R.drawable.mdi_package_variant
    "pdf" -> R.drawable.mdi_file_pdf_box
    "doc", "docx", "docm", "dot", "dotx", "dotm", "odt", "ott", "fodt", "rtf" -> R.drawable.mdi_file_word
    "xls", "xlsx", "xlsm", "xlsb", "xlt", "xltx", "xltm", "ods", "ots", "fods", "csv", "tsv" -> R.drawable.mdi_file_excel
    "ppt", "pptx", "pptm", "pps", "ppsx", "ppsm", "pot", "potx", "potm", "odp", "otp", "fodp" -> R.drawable.mdi_file_powerpoint
    "epub", "mobi", "azw", "azw3" -> R.drawable.mdi_file_document
    "xml", "kt", "rs", "json", "py", "js", "sh", "cpp", "java" -> R.drawable.mdi_file_code
    else -> null
}

private val genericMime = setOf("application/octet-stream", "application/zip", "application/x-zip-compressed",
    "application/x-ole-storage", "application/vnd.ms-office", "application/x-cdf", "application/cdfv2", "text/plain")

internal fun fileIconId(file: File, directory: Boolean, suppliedMime: String? = null): Int {
    if (directory) return folderIcon(file.name)
    val supplied = suppliedMime?.substringBefore(';')?.trim()?.lowercase()
    if (supplied != null && supplied !in genericMime) mimeIcon(supplied)?.let { return it }
    extensionIcon(file.extension.lowercase())?.let { return it }
    if (Archives.supports(file)) return R.drawable.mdi_zip_box
    return mimeIcon(Preview.mime(file)) ?: mimeIcon(supplied.orEmpty()) ?: R.drawable.mdi_file
}

internal fun fileGlyph(context: Context, colors: NativeColorScheme, file: File, directory: Boolean,
                       suppliedMime: String? = null): Drawable {
    val id = fileIconId(file,directory,suppliedMime)
    val tint = if (directory) colors.primary else when (id) {
        R.drawable.mdi_package_variant, R.drawable.mdi_file_pdf_box,
        R.drawable.mdi_file_image, R.drawable.mdi_file_music -> colors.tertiary
        R.drawable.mdi_file_video -> colors.primary
        R.drawable.mdi_file -> colors.onSurfaceVariant
        else -> colors.secondary
    }
    return context.getDrawable(id)!!.mutate().apply { setTint(tint) }
}
