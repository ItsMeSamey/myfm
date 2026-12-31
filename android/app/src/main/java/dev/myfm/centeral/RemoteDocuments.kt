package dev.myfm.centeral

import android.content.ContentProvider
import android.content.ContentValues
import android.content.Intent
import android.content.pm.PackageManager
import android.database.MatrixCursor
import android.net.Uri
import android.os.*
import android.os.storage.StorageManager
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import org.json.JSONObject
import java.io.FileNotFoundException

internal const val PARTITION = "myfm_partition"
internal const val TRASH = "myfm_trash"
internal const val THUMBNAIL_VERSION = "myfm_thumbnail_version"
private val columns = arrayOf(Doc.COLUMN_DOCUMENT_ID, Doc.COLUMN_DISPLAY_NAME, Doc.COLUMN_MIME_TYPE,
    Doc.COLUMN_FLAGS, Doc.COLUMN_SIZE)
private val device = Regex("[a-f0-9]{64}_[a-f0-9]{64}")
private val item = Regex("${device.pattern}\\.[a-zA-Z0-9_-]{1,128}")
internal fun isCanonicalHex64(value: String): Boolean =
    value.length == 64 && value.all { it in '0'..'9' || it in 'a'..'f' }
private val io by lazy { Handler(HandlerThread("Centeral files").apply { start() }.looper) }

private fun validName(name: String) = name.isNotEmpty() && name != "." && name != ".." &&
    name.none { it == '/' || it == '\\' || it.isISOControl() }

// DocumentsProvider requires exported=true. This private provider uses only the tree
// operations MyFM calls and accepts read-only ACTION_VIEW grants for individual files.
class RemoteDocuments : ContentProvider() {
    internal lateinit var folders: Folders
    private val app get() = requireNotNull(context)
    override fun onCreate(): Boolean {
        folders = Centeral(app)
        return true
    }

    private fun owner() {
        if (Binder.getCallingUid() != Process.myUid()) throw SecurityException("MyFM only")
    }

    private fun id(uri: Uri, children: Boolean = false, signal: CancellationSignal? = null): Pair<String,Folders> {
        signal?.throwIfCanceled()
        val tree = Docs.getTreeDocumentId(uri)
        val identity = linkedTreeIdentity(uri)
        val account = identity.account
        val bound = folders.bind(uri)
        val doc = Docs.getDocumentId(uri)
        val base = Docs.buildTreeDocumentUri(app.packageName + ".centeral", tree)
        require(uri == if (children) Docs.buildChildDocumentsUriUsingTree(base, doc)
            else Docs.buildDocumentUriUsingTree(base, doc))
        if (children || doc == tree || !item.matches(doc)) owner()
        if (doc == tree) {
            // A synthetic metadata-only row has no typed roots operation
            // to confirm identity. Retain its explicit fresh inspection.
            if (!children) require(account == bound.account(signal))
        } else require(doc.startsWith(account + "_") && (device.matches(doc) || item.matches(doc)))
        // Centeral checks the live account and linked peer on each non-root operation.
        return doc to bound
    }

    override fun query(uri: Uri, projection: Array<out String>?, selection: String?,
                       selectionArgs: Array<out String>?, sortOrder: String?): MatrixCursor =
        queryRows(uri,projection,null)

    override fun query(uri: Uri, projection: Array<out String>?, selection: String?,
                       selectionArgs: Array<out String>?, sortOrder: String?, cancellationSignal: CancellationSignal?): MatrixCursor =
        queryRows(uri,projection,cancellationSignal)

    override fun query(uri: Uri, projection: Array<out String>?, queryArgs: Bundle?,
                       cancellationSignal: CancellationSignal?): MatrixCursor =
        queryRows(uri,projection,cancellationSignal)

    private fun queryRows(uri: Uri, projection: Array<out String>?, signal: CancellationSignal?): MatrixCursor {
        val children = uri.lastPathSegment == "children"
        val (doc,folders) = id(uri, children, signal)
        val root = doc == Docs.getTreeDocumentId(uri)
        val cursor = MatrixCursor(projection ?: columns)
        try {
            if (children) {
                val rootAccount = if (root) linkedTreeIdentity(uri).account else null
                val entries = if (rootAccount != null) folders.roots(rootAccount,signal) else folders.list(doc,signal)
                val accountPrefix = rootAccount?.plus("_") ?: ""
                for (i in 0 until entries.length()) {
                    if ((i and 63) == 0) signal?.throwIfCanceled()
                    val row = entries.getJSONObject(i)
                    val key = row.getString("id")
                    if (root) require(device.matches(key) && key.startsWith(accountPrefix))
                    else require(item.matches(key) && key.substringBefore('.') == doc.substringBefore('.'))
                    cursor.entry(row, device.matches(doc))
                }
            } else if (root) {
                cursor.newRow().add(Doc.COLUMN_DOCUMENT_ID, doc).add(Doc.COLUMN_DISPLAY_NAME, "Devices")
                    .add(Doc.COLUMN_MIME_TYPE, Doc.MIME_TYPE_DIR).add(Doc.COLUMN_FLAGS, 0)
            } else cursor.entry(folders.stat(doc,signal))
            signal?.throwIfCanceled()
            return cursor
        } catch (failure: Throwable) { cursor.close(); throw failure }
    }

    private fun MatrixCursor.entry(row: JSONObject, deviceRoot: Boolean = false) {
        val key = row.getString("id")
        val name = row.getString("name")
        // A linked device selector is a display label, not a path component.
        require(if(device.matches(key))name.isNotEmpty()&&name.none(Char::isISOControl) else validName(name))
        val mime = row.getString("mime")
        val dir = mime == Doc.MIME_TYPE_DIR
        val disk = if (deviceRoot && dir) row.optJSONObject("partition") else null
        var flags = 0
        if (item.matches(key) && row.optBoolean("writable") && Binder.getCallingUid() == Process.myUid()) {
            flags = if (dir) Doc.FLAG_DIR_SUPPORTS_CREATE else Doc.FLAG_SUPPORTS_WRITE
            if (disk == null && row.optBoolean("rename", true)) flags = flags or Doc.FLAG_SUPPORTS_RENAME
            if (disk == null && row.optBoolean("delete", true)) flags = flags or Doc.FLAG_SUPPORTS_DELETE
        }
        val thumbnail=row.optString("thumbnailVersion").takeIf {
            !dir && item.matches(key) && !row.optBoolean("trashed") && isCanonicalHex64(it)
        }
        newRow().add(Doc.COLUMN_DOCUMENT_ID, key).add(Doc.COLUMN_DISPLAY_NAME, name)
            .add(Doc.COLUMN_MIME_TYPE, mime).add(Doc.COLUMN_FLAGS, flags)
            .add(Doc.COLUMN_SIZE, row.optLong("size", -1).takeIf { it >= 0 && !dir })
            .add(PARTITION, disk?.toString())
            .add(THUMBNAIL_VERSION,thumbnail)
            .add(TRASH, when { row.optBoolean("trashed") -> 2; row.optBoolean("trash",true) -> 1; else -> 0 })
    }

    // ContentProvider.call does not enforce URI permissions. Never act for another UID.
    @Suppress("DEPRECATION")
    override fun call(method: String, arg: String?, extras: Bundle?): Bundle {
        owner()
        val args = requireNotNull(extras)
        val uri = requireNotNull(args.getParcelable<Uri>("uri"))
        val (doc,folders) = id(uri)
        require(item.matches(doc))
        val result = Bundle()
        if (method == "android:deleteDocument") {
            check(folders.change("delete", doc).getBoolean("ok"))
        } else {
            val op = when (method) {
                "android:createDocument" -> "create"
                "android:renameDocument" -> "rename"
                else -> throw UnsupportedOperationException(method)
            }
            val name = requireNotNull(args.getString(Doc.COLUMN_DISPLAY_NAME))
            require(validName(name))
            val key = folders.change(op, doc) {
                put("name", name)
                if (op == "create") put("mime", requireNotNull(args.getString(Doc.COLUMN_MIME_TYPE)))
            }.getString("id")
            require(item.matches(key) && key.substringBefore('.') == doc.substringBefore('.'))
            result.putParcelable("uri", Docs.buildDocumentUriUsingTree(uri, key))
        }
        app.contentResolver.notifyChange(uri, null, 0)
        return result
    }

    override fun getType(uri: Uri): String? {
        if (Binder.getCallingUid() != Process.myUid() &&
            app.checkCallingUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) != PackageManager.PERMISSION_GRANTED)
            return null
        val (doc,folders) = id(uri)
        return if (item.matches(doc)) folders.stat(doc).getString("mime") else Doc.MIME_TYPE_DIR
    }

    override fun openFile(uri: Uri, mode: String) = openFile(uri, mode, null)
    override fun openFile(uri: Uri, mode: String, signal: CancellationSignal?): ParcelFileDescriptor {
        if (mode != "r") owner()
        val (doc,folders) = id(uri,signal=signal)
        if (!item.matches(doc)) throw FileNotFoundException()
        signal?.throwIfCanceled()
        val row = folders.stat(doc, signal)
        signal?.throwIfCanceled()
        if (row.getString("mime") == Doc.MIME_TYPE_DIR) throw FileNotFoundException()
        val size = row.optLong("size", -1)
        if (mode == "r" && size < 0) return stream(folders,doc, signal)
        val handle = RemoteHandle(folders, doc, size, mode, row.optBoolean("writable")) {
            app.contentResolver.notifyChange(uri, null, 0)
        }
        val access = ParcelFileDescriptor.parseMode(mode) and ParcelFileDescriptor.MODE_READ_WRITE
        return app.getSystemService(StorageManager::class.java).openProxyFileDescriptor(access, handle, io)
            .also { try { signal?.throwIfCanceled(); handle.prepare() } catch (e: Exception) { it.close(); throw e } }
    }

    private fun stream(folders:Folders,doc: String, signal: CancellationSignal?): ParcelFileDescriptor {
        val pipe = ParcelFileDescriptor.createReliablePipe()
        Thread {
            val out = ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])
            try {
                var offset = 0L
                while (true) {
                    signal?.throwIfCanceled()
                    val block = folders.read(doc, offset, BLOCK, signal)
                    signal?.throwIfCanceled()
                    if (block.isEmpty()) break
                    out.write(block)
                    offset += block.size
                }
            } catch (failure: Exception) {
                runCatching { pipe[1].closeWithError(failure.message ?: "Linked read failed") }
            } finally { out.close() }
        }.start()
        return pipe[0]
    }

    override fun insert(uri: Uri, values: ContentValues?) = throw UnsupportedOperationException()
    override fun update(uri: Uri, values: ContentValues?, selection: String?, args: Array<out String>?) =
        throw UnsupportedOperationException()
    override fun delete(uri: Uri, selection: String?, args: Array<out String>?) = throw UnsupportedOperationException()
}
