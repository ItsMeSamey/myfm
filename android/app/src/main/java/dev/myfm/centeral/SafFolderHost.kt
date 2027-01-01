// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.content.ContentResolver
import android.graphics.Bitmap
import android.graphics.Point
import android.net.Uri
import android.os.Build
import android.os.CancellationSignal
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.system.Os
import android.system.OsConstants.S_ISREG
import java.io.FileDescriptor
import android.util.Size
import dev.myfm.RemoteEntry
import dev.myfm.RemoteFiles
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.security.MessageDigest
import java.util.UUID

/** Captured independently approved share record. Local filesystem permission
 * alone grants no remote share. No grant is taken/released by host I/O. */
internal data class SafHostGrant(val account:String, val shareId:String, val revision:Long,
    val tree:Uri, val writable:Boolean) {
    init {
        require(account.matches(Regex("[a-f0-9]{64}")) && shareId.matches(Regex("[a-zA-Z0-9_-]{1,128}")) && revision > 0)
        val authority = requireNotNull(tree.authority)
        require(authority!="dev.myfm.centeral" && authority!="com.smallthingz.centeral.ipc" &&
            authority!="com.smallthingz.centeral.folders" && authority!="app.itsmesamey.myfm.centeral" &&
            authority!="app.itsmesamey.mysync.ipc" &&
            authority!="app.itsmesamey.mysync.folders") { "Cannot reshare a linked device as local storage" }
        require(tree.scheme == "content" && Docs.isTreeUri(tree) &&
            tree == Docs.buildTreeDocumentUri(authority, Docs.getTreeDocumentId(tree)))
    }
}

internal class SafHostThumbnailFailure(val code:String,cause:Throwable?=null):IOException(code,cause)

private inline fun <T> thumbnailStep(code:String,block:()->T):T=try{block()}
catch(cancelled:android.os.OperationCanceledException){throw cancelled}
catch(failure:SafHostThumbnailFailure){throw failure}
catch(failure:Exception){throw SafHostThumbnailFailure(code,failure)}

/** Provider may return a slightly larger raster or non-sRGB color space.
 * Resize/convert only when needed; the common already bounded sRGB raster
 * encodes directly and canonicalizer avoids another compressed copy. */
internal fun encodeSafThumbnail(image:Bitmap):ByteArray {
    require(image.width in 1..32768&&image.height in 1..32768&&
        image.width.toLong()*image.height<=16_000_000)
    val largest=maxOf(image.width,image.height)
    val scale=minOf(1f,128f/largest)
    val convert=largest>128||image.colorSpace?.isSrgb!=true
    val raster=if(convert)Bitmap.createBitmap(maxOf(1,(image.width*scale).toInt()),
        maxOf(1,(image.height*scale).toInt()),Bitmap.Config.ARGB_8888) else image
    return try{
        if(convert)android.graphics.Canvas(raster).drawBitmap(image,null,
            android.graphics.Rect(0,0,raster.width,raster.height),android.graphics.Paint(android.graphics.Paint.FILTER_BITMAP_FLAG))
        ByteArrayOutputStream(2048).use{out->
            check(raster.compress(Bitmap.CompressFormat.PNG,100,out))
            canonicalSafThumbnailPng(out.toByteArray())
        }
    }finally{if(raster!==image)raster.recycle()}
}

internal data class SafHostReply(val result:Any, val raw:ByteArray = ByteArray(0))

// Existing native wire DIGEST_MAX (src/service/desktop_folder_rw/wire.rs).
// Above it, stat deliberately omits digestVersion; ordinary reads still work.
// Do not expand independently until peer and request deadline agree.
private const val DIGEST_MAX=256L*1024*1024
private const val DIGEST_BLOCK=64*1024

/** One original broad host lifetime and one actual approved SAF root.
 * Handles are random, memory-only and minted only from complete local listings.
 * A provider's document ID is its actual identity; metadata receipts reject
 * changes observed since listing. No filesystem path is accepted from peer.
 * Sequential access is owned by the native retained mode9 host actor. */
internal class SafFolderHost(private val resolver:ContentResolver, private val original:SafHostGrant,
    private val currentGrant:()->SafHostGrant?) {
    private data class Row(val handle:String, val entry:RemoteEntry, val parent:String?,val contentRevision:Long)
    private val rows=linkedMapOf<String,Row>()
    private val byUri=hashMapOf<Uri,String>()
    private val children=hashMapOf<String,MutableSet<String>>()
    private val rootUri=Docs.buildDocumentUriUsingTree(original.tree, Docs.getTreeDocumentId(original.tree))
    private val rootHandle=UUID.randomUUID().toString()

    private fun fence(signal:CancellationSignal?, write:Boolean=false) {
        signal?.throwIfCanceled()
        check(currentGrant() == original) { "Original folder share changed; refresh" }
        check(resolver.persistedUriPermissions.any {
            it.uri == original.tree && it.isReadPermission && (!original.writable || it.isWritePermission)
        }) { "Original folder grant was removed" }
        check(!write || original.writable) { "Shared folder is read only" }
    }

    private fun port(signal:CancellationSignal?,write:Boolean=false)=
        RemoteFiles(resolver,{fence(signal,write)},queryCancellation=signal)

    private fun verifyUri(uri:Uri) {
        require(uri.authority==rootUri.authority && Docs.isTreeUri(uri) &&
            uri==Docs.buildDocumentUriUsingTree(original.tree,Docs.getDocumentId(uri))) { "Document belongs to another share" }
    }
    private fun name(value:String) {
        require(value.isNotEmpty() && value !in setOf(".","..") && value.toByteArray().size<=255 &&
            value.none { it=='/' || it=='\\' || it.isISOControl() }) { "Invalid file name" }
    }
    private fun mime(value:String) {
        require(value.toByteArray().size<=255 && value.count { it=='/' }==1 &&
            value.substringBefore('/').isNotEmpty() && value.substringAfter('/').isNotEmpty() &&
            value.all { it.code in 33..126 }) { "Invalid MIME type" }
    }
    private fun verifyEntry(entry:RemoteEntry) {
        verifyUri(entry.uri);name(entry.name);mime(entry.mime)
        require(entry.directory == (entry.mime==Doc.MIME_TYPE_DIR))
    }
    private fun capability(entry:RemoteEntry,flag:Int) = entry.flags and flag!=0
    private fun writable(entry:RemoteEntry)=original.writable &&
        capability(entry,if(entry.directory) Doc.FLAG_DIR_SUPPORTS_CREATE else Doc.FLAG_SUPPORTS_WRITE)
    private fun version(row:Row):String? {
        val e=row.entry
        if(e.directory || e.size < 0 || e.modifiedMillis==null || !capability(e,Doc.FLAG_SUPPORTS_THUMBNAIL)) return null
        return MessageDigest.getInstance("SHA-256").digest("${row.handle}:${e.size}:${e.modifiedMillis}:${row.contentRevision}".toByteArray()).toHexString()
    }
    // Match the existing native digest bound and stat-only capability.
    // Unlike a thumbnail, a digest receipt requires an actual regular
    // descriptor with exact kernel identity and high-resolution timestamps.
    private data class DigestStamp(val dev:Long,val inode:Long,val size:Long,
        val modifiedSec:Long,val modifiedNano:Long,val changedSec:Long,val changedNano:Long)
    private fun digestStamp(fd:FileDescriptor):DigestStamp {
        val stat=Os.fstat(fd)
        require(S_ISREG(stat.st_mode)) { "Digest requires a regular file" }
        return DigestStamp(stat.st_dev,stat.st_ino,stat.st_size,
            stat.st_mtim.tv_sec,stat.st_mtim.tv_nsec,stat.st_ctim.tv_sec,stat.st_ctim.tv_nsec)
    }
    private fun digestVersion(row:Row,stamp:DigestStamp):String =
        MessageDigest.getInstance("SHA-256").digest(
            "${row.handle}:${row.contentRevision}:${row.entry.modifiedMillis}:$stamp".toByteArray()).toHexString()
    private fun digestEligible(row:Row)=!row.entry.directory &&
        row.entry.size in 0..DIGEST_MAX
    private fun digestCapability(row:Row,files:RemoteFiles,signal:CancellationSignal?):String? {
        if(!digestEligible(row))return null
        fence(signal)
        // Non-seekable or otherwise unsupported SAF providers still have a
        // normal stat; never advertise a digest for them.
        val stamp=try {
            resolver.openFileDescriptor(row.entry.uri,"r",signal)?.use{digestStamp(it.fileDescriptor)}
        } catch(cancelled:android.os.OperationCanceledException){throw cancelled}
          catch(failure:Exception){null}
        fence(signal)
        row(row.handle,files)
        return stamp?.takeIf{it.size==row.entry.size}?.let{digestVersion(row,it)}
    }
    private fun digest(q:JSONObject,files:RemoteFiles,signal:CancellationSignal?):SafHostReply {
        keys(q,"op","id","size","version")
        val r=row(q.getString("id"),files)
        val size=q.getLong("size");val version=q.getString("version")
        require(digestEligible(r)&&size==r.entry.size&&version.matches(Regex("[0-9a-f]{64}"))) {
            "Digest size or version unavailable; refresh"
        }
        fence(signal)
        val hash=MessageDigest.getInstance("SHA-256")
        requireNotNull(resolver.openFileDescriptor(r.entry.uri,"r",signal)){"Cannot open document for digest"}.use{fd->
            val stamp=digestStamp(fd.fileDescriptor)
            check(stamp.size==size&&digestVersion(r,stamp)==version){"Document changed before digest; refresh"}
            val buffer=ByteArray(minOf(DIGEST_BLOCK.toLong(),size).toInt())
            var offset=0L
            while(offset<size){
                fence(signal)
                val n=Os.pread(fd.fileDescriptor,buffer,0,minOf(buffer.size.toLong(),size-offset).toInt(),offset)
                check(n>0){"Document shortened during digest; refresh"}
                hash.update(buffer,0,n);offset+=n
            }
            fence(signal)
            check(digestStamp(fd.fileDescriptor)==stamp){"Document changed during digest; refresh"}
            row(r.handle,files)
            // Reopen that exact URI while the first descriptor is still
            // pinned, so replacement with unchanged SAF metadata is refused.
            requireNotNull(resolver.openFileDescriptor(r.entry.uri,"r",signal)){"Cannot verify document after digest"}.use{fresh->
                check(digestStamp(fresh.fileDescriptor)==stamp&&digestStamp(fd.fileDescriptor)==stamp){
                    "Document replaced during digest; refresh"
                }
            }
            row(r.handle,files)
            fence(signal)
        }
        return SafHostReply(JSONObject().put("id",r.handle).put("size",size).put("version",version)
            .put("sha256",hash.digest().toHexString()))
    }
    private fun rowJson(row:Row)=JSONObject().apply {
        val e=row.entry
        put("id",row.handle);put("name",e.name);put("mime",e.mime)
        put("writable",writable(e))
        put("rename",original.writable && row.parent!=null && capability(e,Doc.FLAG_SUPPORTS_RENAME))
        put("delete",original.writable && row.parent!=null && capability(e,Doc.FLAG_SUPPORTS_DELETE))
        put("trash",false) // SAF trash is not local SharedTrash.
        if(!e.directory && e.size>=0)put("size",e.size)
        version(row)?.let { put("thumbnailVersion",it) }
    }
    private fun remember(e:RemoteEntry,parent:String?,changed:Boolean=false):Row {
        verifyEntry(e)
        val handle=if(parent==null) { require(e.uri==rootUri);rootHandle }
            else byUri[e.uri] ?: UUID.randomUUID().toString()
        val old=rows[handle]
        require(old==null || old.parent==parent) { "Document appeared under another parent" }
        // Provider timestamps may have coarse precision: an acknowledged
        // own write/truncate must invalidate the old thumbnail even when
        // size and modified metadata are unchanged. Memory only.
        val revision=old?.let{if(changed||(!e.directory&&it.entry!=e))Math.addExact(it.contentRevision,1)else it.contentRevision}?:0L
        return Row(handle,e,parent,revision).also {
            rows[handle]=it;byUri[e.uri]=handle
            if(parent!=null)children.getOrPut(parent){linkedSetOf()}.add(handle)
        }
    }
    private fun remove(handle:String) {
        val pending=ArrayDeque<String>();pending.add(handle)
        while(pending.isNotEmpty()) {
            val id=pending.removeLast()
            children.remove(id)?.forEach(pending::addLast)
            rows.remove(id)?.let { row ->
                byUri.remove(row.entry.uri)
                row.parent?.let { parent -> children[parent]?.remove(id) }
            }
        }
    }
    private fun row(id:String,files:RemoteFiles):Row {
        val old=rows[id] ?: error("Unknown folder handle; refresh")
        val observed=files.stat(old.entry.uri)
        verifyEntry(observed)
        // A directory listing changes mtime as entries are created. Its
        // provider identity/name/capability must stay current, not its mtime.
        val expected=old.entry
        val same=if(expected.directory) observed.copy(modifiedMillis=expected.modifiedMillis)==expected else observed==expected
        check(same) { "Document changed; refresh" }
        return if(observed!=expected) remember(observed,old.parent) else old
    }
    private fun keys(q:JSONObject,vararg expected:String) =
        require(q.keys().asSequence().toSet()==expected.toSet()) { "Invalid typed folder request" }
    private fun range(q:JSONObject,length:Int):Long {
        val offset=q.getLong("offset")
        require(length in 1..BLOCK && offset>=0 && offset<=Long.MAX_VALUE-length)
        return offset
    }

    internal fun owns(id:String)=rows.containsKey(id)

    /** Called only by the real native actor after outer request/owner checks.
     * Exceptions are explicit failures; no guessed success or retry. */
    fun answer(q:JSONObject,raw:ByteArray,signal:CancellationSignal? = null):SafHostReply {
        val op=q.getString("op")
        if(op!="write")require(raw.isEmpty())
        val write=op in setOf("create","rename","delete","write","truncate")
        fence(signal,write)
        val files=port(signal,write)
        val reply=when(op) {
            "roots" -> {
                keys(q,"op")
                SafHostReply(JSONArray().put(rowJson(remember(files.stat(rootUri),null))))
            }
            "list" -> {
                keys(q,"op","id")
                val parent=row(q.getString("id"),files)
                require(parent.entry.directory)
                val entries=files.list(parent.entry.uri)
                require(entries.size<=1024) { "Folder exceeds linked listing limit" }
                entries.forEach(::verifyEntry)
                require(entries.map { it.uri }.distinct().size==entries.size &&
                    entries.none { it.uri==rootUri || it.uri==parent.entry.uri }) { "Invalid folder listing" }
                // Retire disappeared descendants; repeated listing has no persistent writes.
                val current=entries.map { it.uri }.toHashSet()
                require(entries.all { e -> byUri[e.uri]?.let { rows[it]?.parent==parent.handle } ?: true }) { "Document appeared under another parent" }
                children[parent.handle]?.filter { rows[it]?.entry?.uri !in current }?.forEach(::remove)
                SafHostReply(JSONArray(entries.map { rowJson(remember(it,parent.handle)) }))
            }
            "stat" -> {
                keys(q,"op","id")
                val r=row(q.getString("id"),files)
                SafHostReply(rowJson(r).apply { digestCapability(r,files,signal)?.let { put("digestVersion",it) } })
            }
            "read" -> {
                keys(q,"op","id","offset","length")
                val r=row(q.getString("id"),files)
                require(!r.entry.directory)
                val length=q.getInt("length");val offset=range(q,length)
                val bytes=ByteArray(length)
                var done=0
                val descriptor=resolver.openFileDescriptor(r.entry.uri,"r",signal) ?: error("Cannot read document")
                descriptor.use {
                    while(done<length) {
                        fence(signal)
                        val n=Os.pread(it.fileDescriptor,bytes,done,length-done,offset+done)
                        if(n==0)break
                        check(n>0);done+=n
                    }
                }
                row(r.handle,files)
                SafHostReply(JSONObject().put("length",done),if(done==length)bytes else bytes.copyOf(done))
            }
            "create" -> {
                keys(q,"op","id","name","mime")
                val parent=row(q.getString("id"),files)
                require(parent.entry.directory && writable(parent.entry))
                val name=q.getString("name");val mime=q.getString("mime")
                name(name);mime(mime)
                val id=files.createTyped(parent.entry.uri,name,mime)
                val created=files.list(parent.entry.uri).singleOrNull { it.uri==id && it.name==name }
                    ?: error("Created document could not be verified")
                SafHostReply(rowJson(remember(created,parent.handle)))
            }
            "rename" -> {
                keys(q,"op","id","name") // Cross-parent move has no current checked SAF operation.
                val r=row(q.getString("id"),files)
                val parent=row(requireNotNull(r.parent),files)
                require(capability(r.entry,Doc.FLAG_SUPPORTS_RENAME))
                val name=q.getString("name");name(name)
                val result=files.rename(parent.entry.uri,r.entry.uri,name,r.entry)
                val updated=files.list(parent.entry.uri).singleOrNull { it.uri==result && it.name==name }
                    ?: error("Renamed document could not be verified")
                remove(r.handle)
                SafHostReply(rowJson(remember(updated,parent.handle)))
            }
            "delete" -> {
                keys(q,"op","id")
                val r=row(q.getString("id"),files)
                require(r.parent!=null && capability(r.entry,Doc.FLAG_SUPPORTS_DELETE))
                files.deleteDisplayed(r.entry.uri,r.entry)
                remove(r.handle)
                SafHostReply(JSONObject().put("ok",true))
            }
            "write", "truncate" -> {
                if(op=="write")keys(q,"op","id","offset") else keys(q,"op","id","size")
                val r=row(q.getString("id"),files)
                require(!r.entry.directory && writable(r.entry) && r.parent!=null)
                val offset=if(op=="write")range(q,raw.size) else q.getLong("size").also { require(it>=0) }
                val descriptor=resolver.openFileDescriptor(r.entry.uri,"rw",signal) ?: error("Cannot write document")
                descriptor.use {
                    if(op=="truncate") { fence(signal,true);Os.ftruncate(it.fileDescriptor,offset) }
                    else {
                        var done=0
                        while(done<raw.size) {
                            fence(signal,true)
                            val n=Os.pwrite(it.fileDescriptor,raw,done,raw.size-done,offset+done)
                            check(n>0);done+=n
                        }
                    }
                }
                val updated=files.stat(r.entry.uri)
                verifyEntry(updated)
                require(updated.name==r.entry.name && updated.mime==r.entry.mime)
                remember(updated,r.parent,changed=true)
                SafHostReply(if(op=="write")JSONObject().put("written",raw.size) else JSONObject().put("ok",true))
            }
            "thumbnail" -> {
                keys(q,"op","id","edge","version")
                val r=thumbnailStep("thumbnail_host_version"){row(q.getString("id"),files)}
                val version=q.getString("version")
                thumbnailStep("thumbnail_host_version"){require(q.getInt("edge")==128 && version(r)==version)}
                val image=thumbnailStep("thumbnail_host_decode"){
                    if(Build.VERSION.SDK_INT>=29) resolver.loadThumbnail(r.entry.uri,Size(128,128),signal)
                    else requireNotNull(Docs.getDocumentThumbnail(resolver,r.entry.uri,Point(128,128),signal))
                }
                val png=try {
                    thumbnailStep("thumbnail_host_png"){
                        encodeSafThumbnail(image)
                    }
                } finally { image.recycle() }
                thumbnailStep("thumbnail_host_version"){row(r.handle,files)}
                SafHostReply(JSONObject().put("version",version).put("length",png.size),png)
            }
            "digest" -> digest(q,files,signal)
            "mount","unmount","trash","restore" -> error("Operation unavailable for this SAF share")
            else -> error("Unknown typed folder operation")
        }
        fence(signal,write)
        return reply
    }
}
