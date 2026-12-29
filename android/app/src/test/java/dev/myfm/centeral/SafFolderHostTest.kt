// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.app.Application
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Intent
import android.content.pm.ProviderInfo
import android.content.res.AssetFileDescriptor
import android.database.Cursor
import android.database.MatrixCursor
import android.graphics.Bitmap
import android.net.Uri
import android.os.Bundle
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import org.json.JSONArray
import org.json.JSONObject
import org.junit.*
import org.junit.Assert.*
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.shadows.ShadowContentResolver
import java.io.File

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],manifest=Config.NONE,application=Application::class,shadows=[SafHostLinuxShadow::class,SafHostThumbnailResolverShadow::class])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class SafFolderHostTest {
    private val app get()=RuntimeEnvironment.getApplication() as Application
    private val resolver get()=app.contentResolver
    private val authority="owned.myfm.host.fixture"
    private val tree get()=Docs.buildTreeDocumentUri(authority,"root")
    private lateinit var provider:Provider
    private var current:SafHostGrant?=null
    private lateinit var host:SafFolderHost
    private var originalLinux:AutoCloseable?=null
    private fun request(op:String,id:String?=null)=JSONObject().put("op",op).apply { if(id!=null)put("id",id) }
    private fun query(op:String,id:String?=null,fields:JSONObject.()->Unit={}):SafHostReply=
        host.answer(request(op,id).apply(fields),ByteArray(0))
    private fun row(reply:SafHostReply)=(reply.result as JSONArray).getJSONObject(0)
    private fun root()=row(query("roots")).getString("id")
    private fun file(root:String)=row(query("list",root))
    private fun grants()=resolver.persistedUriPermissions.map { Triple(it.uri,it.isReadPermission,it.isWritePermission) }
    private fun bind(writable:Boolean) {
        resolver.persistedUriPermissions.clear()
        resolver.takePersistableUriPermission(tree,Intent.FLAG_GRANT_READ_URI_PERMISSION or
            if(writable)Intent.FLAG_GRANT_WRITE_URI_PERMISSION else 0)
        val g=SafHostGrant("a".repeat(64),"share",1,tree,writable)
        current=g;host=SafFolderHost(resolver,g){current}
    }
    // Robolectric reuses the SDK sandbox across tests with different shadow
    // maps. Libcore's static Linux object may therefore outlive the map under
    // which it was made. Own a fresh real Linux/BlockGuardOs pair under this
    // test's selected shadow, then restore the original pair after each test.
    // The shadow still uses the actual fixture file descriptors and kernel
    // inode/timestamps, not synthesized I/O responses.
    private fun ownedLinux():AutoCloseable {
        val libcore=Class.forName("libcore.io.Libcore")
        val osClass=Class.forName("libcore.io.Os")
        val rawField=libcore.getDeclaredField("rawOs").apply{isAccessible=true}
        val osField=libcore.getDeclaredField("os").apply{isAccessible=true}
        val oldRaw=rawField.get(null);val oldOs=osField.get(null)
        val linux=Class.forName("libcore.io.Linux").getDeclaredConstructor().apply{isAccessible=true}.newInstance()
        check(org.robolectric.shadow.api.Shadow.extract<Any>(linux) is SafHostLinuxShadow) { "Expected original owned descriptor shadow" }
        val guarded=Class.forName("libcore.io.BlockGuardOs").getDeclaredConstructor(osClass).newInstance(linux)
        fun restore(){osField.set(null,oldOs);rawField.set(null,oldRaw)}
        try {
            rawField.set(null,linux);osField.set(null,guarded)
            check(rawField.get(null)===linux && osField.get(null)===guarded)
        } catch(failure:Throwable){restore();throw failure}
        return AutoCloseable { restore() }
    }
    @Before fun start(){
        originalLinux=ownedLinux()
        provider=Provider()
        provider.attachInfo(app,ProviderInfo().apply { authority=this@SafFolderHostTest.authority })
        ShadowContentResolver.registerProviderInternal(authority,provider)
        bind(true)
    }
    @After fun finish(){
        try {
            SafHostDescriptorShadow.afterRead=null
            resolver.persistedUriPermissions.clear()
            if(::provider.isInitialized){
                assertTrue(provider.descriptors.all { !it.fileDescriptor.valid() })
                provider.directory.deleteRecursively()
            }
        } finally { originalLinux?.close() }
    }
    @Test fun exactApprovedGrantAndStableOpaqueHandlesWithoutPersistentWrites(){
        val before=grants();val root=root();val f=file(root)
        assertEquals("sample.bin",f.getString("name"));assertTrue(f.getBoolean("writable"))
        assertNotEquals("sample",f.getString("id"));assertFalse(f.getString("id").contains("content:"))
        assertEquals(f.getString("id"),file(root).getString("id"))
        assertEquals(0,provider.mutations);assertEquals(before,grants())
        assertThrows(IllegalStateException::class.java){query("stat","sample")}
        current=current!!.copy(revision=2)
        assertThrows(IllegalStateException::class.java){query("list",root)}
        assertEquals(0,provider.mutations)
    }
    @Test fun distinctSafHandlesCanShareDisplayNameAndWhitespaceName(){
        val duplicate=provider.directory.resolve("other.bin").apply{writeBytes(byteArrayOf(6))}
        val blank=provider.directory.resolve("blank.bin").apply{writeBytes(byteArrayOf(7))}
        provider.items["other"]=Node("sample.bin","application/octet-stream",duplicate)
        provider.items["blank"]=Node(" ","application/octet-stream",blank)
        val rows=query("list",root()).result as JSONArray
        assertEquals(3,rows.length())
        val entries=(0 until rows.length()).map(rows::getJSONObject)
        assertEquals(2,entries.count{it.getString("name")=="sample.bin"})
        assertEquals(3,entries.map{it.getString("id")}.distinct().size)
        assertArrayEquals(byteArrayOf(7),query("read",entries.single{it.getString("name")==" "}.getString("id")){
            put("offset",0);put("length",4)
        }.raw)
        assertEquals(0,provider.mutations)
    }
    @Test fun rangesAndMutationsUseActualProviderDescriptorReceipts(){
        val root=root();val initial=file(root);val id=initial.getString("id")
        val oldVersion=initial.getString("thumbnailVersion")
        assertArrayEquals(byteArrayOf(3,4,5),query("read",id){put("offset",2);put("length",16)}.raw)
        val write=host.answer(request("write",id).put("offset",1),byteArrayOf(9,8))
        assertEquals(2,(write.result as JSONObject).getInt("written"))
        assertArrayEquals(byteArrayOf(1,9,8,4,5),provider.sample.readBytes())
        val newVersion=file(root).getString("thumbnailVersion")
        assertNotEquals(oldVersion,newVersion) // same-size write, unchanged fixture mtime
        assertEquals(newVersion,file(root).getString("thumbnailVersion"))
        assertTrue((query("truncate",id){put("size",3)}.result as JSONObject).getBoolean("ok"))
        assertArrayEquals(byteArrayOf(1,9,8),provider.sample.readBytes())
        assertTrue((query("truncate",id){put("size",5)}.result as JSONObject).getBoolean("ok"))
        assertArrayEquals(byteArrayOf(1,9,8,0,0),provider.sample.readBytes())
        val created=query("create",root){put("name","new.txt");put("mime","text/plain")}.result as JSONObject
        assertEquals("text/plain",created.getString("mime"))
        val renamed=query("rename",created.getString("id")){put("name","renamed.txt")}.result as JSONObject
        assertEquals("renamed.txt",renamed.getString("name"))
        assertTrue((query("delete",renamed.getString("id")).result as JSONObject).getBoolean("ok"))
        assertFalse(provider.items.values.any { it.name=="renamed.txt" })
        assertEquals(listOf("r","rw","rw","rw"),provider.modes)
    }
    @Test fun digestStatOnlyExactReadOnlyReceiptAndBoundedRealBytes(){
        bind(false)
        val bytes=ByteArray(2*65536+31){(it*19).toByte()}
        provider.sample.writeBytes(bytes)
        val root=root();val listed=file(root);val id=listed.getString("id")
        assertFalse(listed.has("digestVersion"))
        assertFalse((query("stat",root).result as JSONObject).has("digestVersion"))
        val stat=query("stat",id).result as JSONObject
        val version=stat.getString("digestVersion")
        var largest=0;var reads=0
        SafHostDescriptorShadow.afterRead={n->largest=maxOf(largest,n);reads++}
        val result=query("digest",id){put("size",bytes.size);put("version",version)}
        val reply=result.result as JSONObject
        assertEquals(setOf("id","size","version","sha256"),reply.keys().asSequence().toSet())
        assertEquals(id,reply.getString("id"));assertEquals(version,reply.getString("version"))
        assertEquals(bytes.size,reply.getInt("size"))
        assertEquals(java.security.MessageDigest.getInstance("SHA-256").digest(bytes).toHexString(),reply.getString("sha256"))
        assertEquals(0,result.raw.size);assertEquals(65536,largest);assertEquals(3,reads)
        assertEquals(listOf("r","r","r"),provider.modes)
        assertEquals(0,provider.mutations)
        assertArrayEquals(bytes,provider.sample.readBytes())
    }
    @Test fun digestRejectsStaleKernelInodeEvenWhenProviderMetadataUnchanged(){
        val id=file(root()).getString("id")
        val original=query("stat",id).result as JSONObject
        val replacement=provider.directory.resolve("replacement.bin").apply{writeBytes(byteArrayOf(5,4,3,2,1))}
        java.nio.file.Files.move(replacement.toPath(),provider.sample.toPath(),java.nio.file.StandardCopyOption.REPLACE_EXISTING)
        assertThrows(IllegalStateException::class.java){query("digest",id){put("size",5);put("version",original.getString("digestVersion"))}}
        val fresh=query("stat",id).result as JSONObject
        assertNotEquals(original.getString("digestVersion"),fresh.getString("digestVersion"))
        assertArrayEquals(byteArrayOf(5,4,3,2,1),provider.sample.readBytes())
    }
    @Test fun digestRejectsMutationCancellationAndChangedGrantDuringRead(){
        val bytes=ByteArray(65536+1){1}
        provider.sample.writeBytes(bytes)
        val id=file(root()).getString("id")
        fun version()=(query("stat",id).result as JSONObject).getString("digestVersion")
        fun digest(v:String,signal:CancellationSignal?=null)=host.answer(request("digest",id)
            .put("size",bytes.size).put("version",v),ByteArray(0),signal)
        var v=version()
        SafHostDescriptorShadow.afterRead={
            SafHostDescriptorShadow.afterRead=null
            java.io.RandomAccessFile(provider.sample,"rw").use{it.seek(65536);it.write(2)}
            java.nio.file.Files.setLastModifiedTime(provider.sample.toPath(),java.nio.file.attribute.FileTime.fromMillis(12345))
        }
        assertThrows(IllegalStateException::class.java){digest(v)}
        v=version()
        val cancel=CancellationSignal()
        SafHostDescriptorShadow.afterRead={cancel.cancel()}
        assertThrows(android.os.OperationCanceledException::class.java){digest(v,cancel)}
        SafHostDescriptorShadow.afterRead={current=current!!.copy(revision=2)}
        assertThrows(IllegalStateException::class.java){digest(v)}
        assertEquals(0,provider.mutations)
    }
    @Test fun digestEmptyFileAndOversizedSparseFile(){
        provider.sample.writeBytes(ByteArray(0))
        val id=file(root()).getString("id")
        val empty=query("stat",id).result as JSONObject
        val reply=query("digest",id){put("size",0);put("version",empty.getString("digestVersion"))}.result as JSONObject
        assertEquals("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",reply.getString("sha256"))
        java.io.RandomAccessFile(provider.sample,"rw").use{it.setLength(256L*1024*1024+1)}
        val fresh=file(root()).getString("id")
        assertFalse((query("stat",fresh).result as JSONObject).has("digestVersion"))
        assertEquals(listOf("r","r","r"),provider.modes)
    }
    @Test fun staleAndRevokedAndReadOnlyNeverReachEffect(){
        val root=root();val id=file(root).getString("id")
        provider.sample.writeBytes(byteArrayOf(7));provider.modified++
        assertThrows(IllegalStateException::class.java){host.answer(request("write",id).put("offset",0),byteArrayOf(8))}
        assertArrayEquals(byteArrayOf(7),provider.sample.readBytes())
        val fresh=file(root).getString("id")
        resolver.releasePersistableUriPermission(tree,Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        assertThrows(IllegalStateException::class.java){query("delete",fresh)}
        assertTrue(provider.sample.exists());assertTrue(provider.modes.isEmpty())
        bind(false);val readonly=file(root())
        assertFalse(readonly.getBoolean("writable"))
        assertFalse(readonly.getBoolean("delete"))
        assertThrows(IllegalStateException::class.java){query("delete",readonly.getString("id"))}
        assertArrayEquals(byteArrayOf(7),provider.sample.readBytes())
    }
    @Test fun thumbnailRequestUsesBoundedVersionAndFreshHostRaster(){
        val root=root();val row=file(root);val id=row.getString("id")
        val version=row.getString("thumbnailVersion")
        assertThrows(SafHostThumbnailFailure::class.java){query("thumbnail",id){put("edge",128);put("version","0".repeat(64))}}
        assertEquals(0,provider.thumbnails)
        val thumb=query("thumbnail",id){put("edge",128);put("version",version)}
        assertEquals(version,(thumb.result as JSONObject).getString("version"))
        assertTrue(thumb.raw.size in 33..96*1024)
        assertSame(thumb.raw,canonicalSafThumbnailPng(thumb.raw))
        assertEquals(1,provider.thumbnails);assertTrue(provider.modes.isEmpty())
        provider.thumbnailWidth=200;provider.thumbnailHeight=100
        val large=query("thumbnail",id){put("edge",128);put("version",version)}
        val header=java.nio.ByteBuffer.wrap(large.raw)
        assertEquals(128,header.getInt(16));assertEquals(64,header.getInt(20))
        assertSame(large.raw,canonicalSafThumbnailPng(large.raw))
        assertEquals(2,provider.thumbnails)
        // Real canonical PNG, plus one valid synthetic ancillary text chunk:
        // exact metadata removal without changing any image data.
        val tag="tEXt".toByteArray();val data=byteArrayOf(1,2)
        val crc=java.util.zip.CRC32().apply{update(tag);update(data)}
        val chunk=java.nio.ByteBuffer.allocate(14).putInt(data.size).put(tag).put(data).putInt(crc.value.toInt()).array()
        assertArrayEquals(large.raw,canonicalSafThumbnailPng(large.raw.copyOfRange(0,33)+chunk+large.raw.copyOfRange(33,large.raw.size)))
    }
    @Test fun registryRefreshDoesNotRetargetWithdrawnRootHandles(){
        val owner=com.smallthingz.mysync.client.Identity("a".repeat(64),"b".repeat(64),"c".repeat(64))
        val prefs=app.getSharedPreferences("linked-folder-grants",Application.MODE_PRIVATE)
        prefs.edit().clear().commit()
        val shares=SafShareRegistry(app)
        try{
            val initial=shares.add(owner,tree,"Owned",true,Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            var active=true
            val registry=SafFolderHostRegistry(resolver,shares,owner){active}
            fun roots()=(registry.answer(request("roots"),ByteArray(0),null).result as JSONArray)
            val original=roots().getJSONObject(0).getString("id")
            val file=(registry.answer(request("list",original),ByteArray(0),null).result as JSONArray).getJSONObject(0).getString("id")
            shares.remove(owner,initial)
            assertThrows(IllegalStateException::class.java){
                registry.answer(request("delete",file),ByteArray(0),null)
            }
            assertEquals(0,roots().length())
            shares.add(owner,tree,"Owned",true,Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            val successor=roots().getJSONObject(0).getString("id")
            assertNotEquals(original,successor)
            assertThrows(IllegalStateException::class.java){registry.answer(request("list",original),ByteArray(0),null)}
            assertEquals(0,provider.mutations);assertTrue(provider.sample.exists())
            active=false
            assertThrows(IllegalStateException::class.java){roots()}
        }finally{prefs.edit().clear().commit()}
    }
    private data class Node(var name:String,val mime:String,val file:File)
    private inner class Provider:ContentProvider(){
        lateinit var directory:File
        lateinit var sample:File
        val items=linkedMapOf<String,Node>()
        val descriptors=mutableListOf<ParcelFileDescriptor>()
        val modes=mutableListOf<String>()
        var mutations=0
        var thumbnails=0
        var thumbnailWidth=16
        var thumbnailHeight=8
        var modified=1000L
        override fun onCreate():Boolean {
            directory=File(requireNotNull(context).cacheDir,"saf-host-"+java.util.UUID.randomUUID()).apply { mkdir() }
            sample=directory.resolve("sample.bin").apply { writeBytes(byteArrayOf(1,2,3,4,5)) }
            items["root"]=Node("Shared",Doc.MIME_TYPE_DIR,directory)
            items["sample"]=Node("sample.bin","application/octet-stream",sample)
            return true
        }
        private fun uri(id:String)=Docs.buildDocumentUriUsingTree(tree,id)
        override fun getType(uri:Uri)=items[Docs.getDocumentId(uri)]?.mime
        override fun query(uri:Uri,projection:Array<out String>?,selection:String?,selectionArgs:Array<out String>?,sortOrder:String?):Cursor {
            val columns=requireNotNull(projection)
            val id=Docs.getDocumentId(uri)
            assertEquals(tree,Docs.buildTreeDocumentUri(authority,Docs.getTreeDocumentId(uri)))
            val values=if(uri.lastPathSegment=="children")items.entries.filter { id=="root" && it.key!="root" }
                else items.entries.filter { it.key==id }
            return MatrixCursor(columns).apply{
                values.forEach{ (key,node) ->
                    val flags=if(key=="root")Doc.FLAG_DIR_SUPPORTS_CREATE else Doc.FLAG_SUPPORTS_WRITE or Doc.FLAG_SUPPORTS_RENAME or Doc.FLAG_SUPPORTS_DELETE or Doc.FLAG_SUPPORTS_THUMBNAIL
                    addRow(columns.map{when(it){
                        Doc.COLUMN_DOCUMENT_ID -> key;Doc.COLUMN_DISPLAY_NAME -> node.name;Doc.COLUMN_MIME_TYPE -> node.mime
                        Doc.COLUMN_SIZE -> if(key=="root")null else node.file.length()
                        Doc.COLUMN_FLAGS -> flags;Doc.COLUMN_LAST_MODIFIED -> modified;else -> null
                    }})
                }
            }
        }
        override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor {
            val node=items.getValue(Docs.getDocumentId(uri));modes+=mode
            return SafHostDescriptorShadow.open(node.file,mode).also(descriptors::add)
        }
        override fun openTypedAssetFile(uri:Uri,mimeTypeFilter:String,opts:Bundle?,signal:CancellationSignal?):AssetFileDescriptor {
            if(opts?.containsKey(android.content.ContentResolver.EXTRA_SIZE)!=true)
                return requireNotNull(super.openTypedAssetFile(uri,mimeTypeFilter,opts,signal))
            thumbnails++
            val png=directory.resolve("owned-thumb.png")
            Bitmap.createBitmap(thumbnailWidth,thumbnailHeight,Bitmap.Config.ARGB_8888).apply{
                eraseColor(android.graphics.Color.RED);png.outputStream().use{compress(Bitmap.CompressFormat.PNG,100,it)};recycle()
            }
            return AssetFileDescriptor(SafHostDescriptorShadow.open(png,"r").also(descriptors::add),0,png.length())
        }
        override fun call(method:String,arg:String?,extras:Bundle?):Bundle{
            val e=requireNotNull(extras)
            val id=Docs.getDocumentId(requireNotNull(e.getParcelable<Uri>("uri")))
            val name=e.getString(Doc.COLUMN_DISPLAY_NAME)
            return when(method){
                "android:createDocument"->{
                    assertEquals("root",id);mutations++
                    val key=java.util.UUID.randomUUID().toString();val mime=requireNotNull(e.getString(Doc.COLUMN_MIME_TYPE))
                    items[key]=Node(requireNotNull(name),mime,directory.resolve(key).apply { createNewFile() })
                    Bundle().apply{putParcelable("uri",uri(key))}
                }
                "android:renameDocument"->{ mutations++;items.getValue(id).name=requireNotNull(name);Bundle().apply{putParcelable("uri",uri(id))} }
                "android:deleteDocument"->{ mutations++;assertTrue(items.remove(id)!!.file.delete());Bundle() }
                else->error(method)
            }
        }
        override fun insert(uri:Uri,values:ContentValues?)=error("unexpected")
        override fun update(uri:Uri,values:ContentValues?,selection:String?,selectionArgs:Array<out String>?)=error("unexpected")
        override fun delete(uri:Uri,selection:String?,selectionArgs:Array<out String>?)=error("unexpected")
    }
}
