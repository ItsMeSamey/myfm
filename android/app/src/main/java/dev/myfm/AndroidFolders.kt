package dev.myfm

import android.content.ContentResolver
import android.content.Intent
import android.database.Cursor
import android.os.OperationCanceledException
import android.os.RemoteException
import java.nio.file.AccessDeniedException
import java.nio.file.NoSuchFileException
import java.nio.file.NotDirectoryException
import kotlinx.coroutines.CancellationException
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
        val key = try { Docs.getTreeDocumentId(tree) } catch(_:IllegalArgumentException) { return false }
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
        return readAndroidFolderRows(resolver.query(uri,columns,null,null,null),tree,id,dir)
    }
}

/** Read only a complete authorized provider listing. Empty is a valid
 * successful result; loading/partial/error is never published as empty. */
internal fun readAndroidFolderRows(cursor: Cursor?, tree: Uri, id: String, dir: File): List<Entry> {
    if (cursor == null) throw IOException("Folder provider returned no listing cursor")
    return cursor.use {
        val result = mutableListOf<Entry>()
        while (it.moveToNext()) {
            val name = it.getString(1) ?: continue
            val child = it.getString(0)
            if (name.isEmpty() || name == "." || name == ".." || '/' in name || child != "$id/$name") continue
            result.add(Entry(File(dir,name),it.getString(2)==Doc.MIME_TYPE_DIR,it.getLong(3),it.getLong(4),
                document=Docs.buildDocumentUriUsingTree(tree,child)))
        }
        val extra = it.extras
        val error = extra.getString(Docs.EXTRA_ERROR)
        if (error != null) throw IOException("Folder provider error: "+error.ifBlank { "no error detail supplied" })
        if (extra.getBoolean(Docs.EXTRA_LOADING)) throw IOException("Folder provider listing is incomplete (still loading)")
        result
    }
}

internal class ScopedFolderReadFailure(val accessDenied: Boolean, message: String, cause: Throwable) : IOException(message,cause)
internal fun scopedFailureDetail(error: Throwable): String {
    val detail = error.message?.takeIf { it.isNotBlank() }
    val kind = when (error) {
        is AccessDeniedException, is SecurityException -> "Access denied"
        is NoSuchFileException -> "Folder not found"
        is NotDirectoryException -> "Not a directory"
        is android.content.ActivityNotFoundException -> "No folder chooser or Files application available"
        is RemoteException -> "Reader service error"
        else -> null
    }
    return if (kind == null) detail ?: error.javaClass.simpleName
        else if (detail == null) kind else "$kind: $detail"
}

// Preserve existing authorized-reader precedence and local visibility. A
// complete empty list wins. If all attempts fail, surface an actual cause
// rather than misclassifying any I/O failure as missing permission.
internal fun androidEntries(enabled: Set<Mode>, granted: () -> List<Entry>?, read: (Mode) -> List<Entry>): List<Entry> {
    val failures = mutableListOf<ScopedFolderReadFailure>()
    fun record(route: String, failure: Exception) {
        if (failure is CancellationException || failure is OperationCanceledException) throw failure
        val denied = failure is SecurityException || failure is AccessDeniedException
        failures += ScopedFolderReadFailure(denied,"$route: "+scopedFailureDetail(failure),failure)
    }
    for (mode in listOf(Mode.Root,Mode.Shizuku)) {
        if (mode !in enabled) continue
        try { return read(mode) }
        catch (failure: IOException) { record(mode.name,failure) }
        catch (failure: SecurityException) { record(mode.name,failure) }
        catch (failure: RemoteException) { record(mode.name,failure) }
        catch (failure: IllegalStateException) { record(mode.name,failure) }
    }
    try { granted()?.let { return it } }
    catch (failure: IOException) { record("Granted folder",failure) }
    catch (failure: RuntimeException) { record("Granted folder",failure) }
    try { return read(Mode.Local) }
    catch (failure: IOException) { record("Local folder",failure) }
    catch (failure: SecurityException) { record("Local folder",failure) }
    // Prefer the first real non-permission failure in existing reader order;
    // local denial must not overwrite an explicit provider I/O/partial error.
    val primary = failures.firstOrNull { !it.accessDenied } ?: failures.first()
    failures.filter { it !== primary }.forEach(primary::addSuppressed)
    throw primary
}
