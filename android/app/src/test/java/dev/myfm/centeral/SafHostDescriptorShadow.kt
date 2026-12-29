// SPDX-License-Identifier: MIT
package dev.myfm.centeral

import android.os.ParcelFileDescriptor
import android.system.ErrnoException
import android.system.OsConstants
import android.system.StructStat
import android.system.StructTimespec
import java.io.File
import java.io.FileDescriptor
import java.io.FileInputStream
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.util.IdentityHashMap
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.annotation.Resetter
import org.robolectric.shadows.ShadowLinux

/** Test-only actual host file descriptors. Positional bytes are transferred
 * through the exact descriptor's FileChannel; no fixture supplies results.
 * PFD remains sole close owner. Android kernel Binder/FD transport not claimed. */
internal object SafHostDescriptorShadow {
    private data class Entry(val read:FileInputStream, val write:FileOutputStream?)
    private val open=IdentityHashMap<FileDescriptor,Entry>()
    fun open(file:File, mode:String):ParcelFileDescriptor {
        val pfd=ParcelFileDescriptor.open(file,if(mode=="r")ParcelFileDescriptor.MODE_READ_ONLY else ParcelFileDescriptor.MODE_READ_WRITE)
        val fd=pfd.fileDescriptor
        try { synchronized(open){check(open.put(fd,Entry(FileInputStream(fd),if(mode=="r")null else FileOutputStream(fd)))==null)};return pfd }
        catch(failure:Throwable){pfd.close();throw failure}
    }
    private fun owner(fd:FileDescriptor):Entry=synchronized(open){
        if(!fd.valid())throw ErrnoException("owned descriptor",OsConstants.EBADF)
        open[fd]?:throw ErrnoException("owned descriptor",OsConstants.EBADF)
    }
    var afterRead:((Int)->Unit)?=null
    fun read(fd:FileDescriptor,bytes:ByteArray,off:Int,len:Int,pos:Long):Int {
        return owner(fd).read.channel.read(ByteBuffer.wrap(bytes,off,len),pos).coerceAtLeast(0).also{afterRead?.invoke(it)}
    }
    // Follow the actual JVM descriptor's kernel inode, not the fixture's
    // mutable provider path; replacement therefore does not retarget fstat.
    fun stat(fd:FileDescriptor):StructStat {
        owner(fd)
        val number=FileDescriptor::class.java.getDeclaredField("fd").apply{isAccessible=true}.getInt(fd)
        val a=java.nio.file.Files.readAttributes(java.nio.file.Path.of("/proc/self/fd/$number"),
            "unix:dev,ino,mode,nlink,uid,gid,size,lastAccessTime,lastModifiedTime,ctime")
        fun num(key:String)=(a.getValue(key) as Number).toLong()
        fun time(key:String)=(a.getValue(key) as java.nio.file.attribute.FileTime).toInstant().let{
            StructTimespec(it.epochSecond,it.nano.toLong())
        }
        return StructStat(num("dev"),num("ino"),num("mode").toInt(),num("nlink"),num("uid").toInt(),
            num("gid").toInt(),0,num("size"),time("lastAccessTime"),time("lastModifiedTime"),time("ctime"),0,0)
    }
    fun write(fd:FileDescriptor,bytes:ByteArray,off:Int,len:Int,pos:Long)=
        requireNotNull(owner(fd).write).channel.write(ByteBuffer.wrap(bytes,off,len),pos)
    fun truncate(fd:FileDescriptor,size:Long) {
        val channel=requireNotNull(owner(fd).write).channel
        if(size<=channel.size())channel.truncate(size)
        else channel.write(ByteBuffer.wrap(byteArrayOf(0)),size-1)
    }
    fun reset(){afterRead=null;synchronized(open){check(open.keys.none { it.valid() }) { "Original provider descriptor leaked" };open.clear()}}
}
@Implements(className="libcore.io.Linux",minSdk=26,isInAndroidSdk=false)
class SafHostLinuxShadow:ShadowLinux(){
    @Implementation protected override fun fstat(fd:FileDescriptor)=SafHostDescriptorShadow.stat(fd)
    @Implementation protected override fun pread(fd:FileDescriptor,bytes:ByteArray,off:Int,len:Int,pos:Long)=
        SafHostDescriptorShadow.read(fd,bytes,off,len,pos)
    @Implementation protected fun pwrite(fd:FileDescriptor,bytes:ByteArray,off:Int,len:Int,pos:Long)=
        SafHostDescriptorShadow.write(fd,bytes,off,len,pos)
    @Implementation protected fun ftruncate(fd:FileDescriptor,size:Long)=SafHostDescriptorShadow.truncate(fd,size)
    companion object { @JvmStatic @Resetter fun reset()=SafHostDescriptorShadow.reset() }
}

/** Native Robolectric ImageDecoder FileDescriptor path isn't supported on
 * the JVM. Test adapter opens the real fixture provider's typed asset,
 * decodes its actual bytes (not a supplied bitmap), then the product host
 * still performs version checks and PNG encoding. Physical FD decode is
 * explicitly not qualified by this shadow. */
@Implements(android.content.ContentResolver::class)
class SafHostThumbnailResolverShadow:org.robolectric.shadows.ShadowContentResolver() {
    @org.robolectric.annotation.RealObject private lateinit var resolver:android.content.ContentResolver
    @Implementation
    protected fun loadThumbnail(uri:android.net.Uri,size:android.util.Size,signal:android.os.CancellationSignal?):android.graphics.Bitmap {
        signal?.throwIfCanceled()
        val opts=android.os.Bundle().apply { putParcelable(android.content.ContentResolver.EXTRA_SIZE,android.graphics.Point(size.width,size.height)) }
        val asset=requireNotNull(resolver.openTypedAssetFileDescriptor(uri,"image/*",opts,signal))
        return asset.createInputStream().use { input ->
            val bytes=input.readNBytes(96*1024+1)
            require(bytes.size<=96*1024)
            requireNotNull(android.graphics.BitmapFactory.decodeByteArray(bytes,0,bytes.size))
        }
    }
}
