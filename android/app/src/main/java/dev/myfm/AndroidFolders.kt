package dev.myfm

import android.content.ContentResolver
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import java.io.File
import java.io.IOException

private const val STORAGE = "com.android.externalstorage.documents"

internal data class AndroidFolder(val id: String, val root: String) {
    companion object {
        fun find(home: File, dir: File): AndroidFolder? {
            if (!dir.isAbsolute || dir.normalize() != dir) return null
            val volume = when {
                dir.startsWith(home) -> home
                dir.path.startsWith("/storage/") -> File("/storage",dir.path.removePrefix("/storage/").substringBefore('/'))
                    .takeIf { it.name.matches(Regex("[a-fA-F0-9]{4}-[a-fA-F0-9]{4}")) } ?: return null
                else -> return null
            }
            val path = dir.relativeTo(volume).invariantSeparatorsPath
            val parts = path.split('/')
            if (parts.size < 2 || parts[0] != "Android" || parts[1] !in listOf("data","obb") ||
                parts.any { it.isEmpty() || it == ".." || it == "." }) return null
            val prefix = if (volume == home) "primary:" else volume.name + ":"
            return AndroidFolder(prefix + path,prefix + "Android/" + parts[1])
        }
    }

    fun filesIntent() = Intent(Intent.ACTION_VIEW)
        .setDataAndType(Docs.buildDocumentUri(STORAGE,id),Doc.MIME_TYPE_DIR)

    fun picker() = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
        .putExtra(Docs.EXTRA_INITIAL_URI,Docs.buildDocumentUri(STORAGE,id))
        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)

    fun covers(tree: Uri): Boolean {
        if (tree.scheme != "content" || tree.authority != STORAGE || !Docs.isTreeUri(tree)) return false
        val key = Docs.getTreeDocumentId(tree)
        return (key == root || key.startsWith("$root/")) && (id == key || id.startsWith("$key/")) &&
            tree == Docs.buildTreeDocumentUri(STORAGE,key)
    }

    fun retain(resolver: ContentResolver, tree: Uri) {
        require(covers(tree)) { "Select the requested folder" }
        list(resolver,tree,File("/"))
        resolver.takePersistableUriPermission(tree,Intent.FLAG_GRANT_READ_URI_PERMISSION)
    }

    fun granted(resolver: ContentResolver, dir: File): List<Entry>? {
        val grant = resolver.persistedUriPermissions.firstOrNull { it.isReadPermission && covers(it.uri) }
        return grant?.let { list(resolver,it.uri,dir) }
    }

    private fun list(resolver: ContentResolver, tree: Uri, dir: File): List<Entry> {
        val uri = Docs.buildChildDocumentsUriUsingTree(tree,id)
        val columns = arrayOf(Doc.COLUMN_DOCUMENT_ID,Doc.COLUMN_DISPLAY_NAME,Doc.COLUMN_MIME_TYPE,
            Doc.COLUMN_SIZE,Doc.COLUMN_LAST_MODIFIED)
        val cursor = resolver.query(uri,columns,null,null,null) ?: throw IOException("Folder unavailable")
        return cursor.use {
            val result = mutableListOf<Entry>()
            while (it.moveToNext()) {
                val name = it.getString(1) ?: continue
                val child = it.getString(0)
                if (name.isEmpty() || name == "." || name == ".." || '/' in name || child != "$id/$name") continue
                result.add(Entry(File(dir,name),it.getString(2)==Doc.MIME_TYPE_DIR,it.getLong(3),it.getLong(4),
                    document=Docs.buildDocumentUriUsingTree(tree,child)))
            }
            check(!it.extras.getBoolean(Docs.EXTRA_LOADING) && it.extras.getString(Docs.EXTRA_ERROR)==null)
            result
        }
    }
}

// A successful empty directory is valid. Only access failures try the next reader.
internal fun androidEntries(enabled: Set<Mode>, granted: () -> List<Entry>?, read: (Mode) -> List<Entry>): List<Entry> {
    for (mode in listOf(Mode.Root,Mode.Shizuku)) {
        if (mode !in enabled) continue
        try { return read(mode) }
        catch (_: IOException) {}
        catch (_: SecurityException) {}
        catch (_: android.os.RemoteException) {}
        catch (_: IllegalStateException) {}
    }
    try { granted()?.let { return it } }
    catch (_: IOException) {}
    catch (_: RuntimeException) {}
    return read(Mode.Local)
}
