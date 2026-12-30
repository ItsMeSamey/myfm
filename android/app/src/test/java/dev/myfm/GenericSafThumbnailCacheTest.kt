package dev.myfm

import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.pm.ProviderInfo
import android.content.res.AssetFileDescriptor
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.drawable.BitmapDrawable
import android.net.Uri
import android.os.Bundle
import android.os.CancellationSignal
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.widget.ImageView
import dev.myfm.centeral.SafHostThumbnailResolverShadow
import kotlinx.coroutines.*
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.shadows.ShadowContentResolver
import java.io.File
import java.nio.file.Files
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

/** Real owned thumbnail bytes through the existing JVM typed-asset decoder
 * shadow; the production cache and same-URI request admission are unmodified. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],shadows=[SafHostThumbnailResolverShadow::class])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class GenericSafThumbnailCacheTest {
    @Test fun sameSizeNewTimestampLoadsNewRasterButUnknownTimestampKeepsOldKey() {
        val app=RuntimeEnvironment.getApplication()
        val main=shadowOf(Looper.getMainLooper())
        val dir=Files.createTempDirectory(app.cacheDir.toPath(),"owned-generic-thumb-").toFile()
        fun png(name:String,color:Int)=dir.resolve(name).apply{
            val image=Bitmap.createBitmap(12,12,Bitmap.Config.ARGB_8888)
            try { image.eraseColor(color);outputStream().use{check(image.compress(Bitmap.CompressFormat.PNG,100,it))} }
            finally {image.recycle()}
        }
        val red=png("red.png",Color.RED)
        val blue=png("blue.png",Color.BLUE)
        val green=png("green.png",Color.GREEN)
        val selected=AtomicReference<File>(red)
        val calls=AtomicInteger()
        val authority="owned.myfm.generic.thumbnail"
        val uri=Docs.buildDocumentUri(authority,"original")
        val provider=object:ContentProvider(){
            override fun onCreate()=true
            override fun getType(uri:Uri)="image/png"
            override fun query(uri:Uri,projection:Array<out String>?,selection:String?,selectionArgs:Array<out String>?,sortOrder:String?)=
                error("Unexpected new metadata query")
            override fun openTypedAssetFile(actual:Uri,mimeTypeFilter:String,opts:Bundle?,signal:CancellationSignal?):AssetFileDescriptor {
                assertEquals(uri,actual);assertEquals("image/*",mimeTypeFilter)
                assertTrue(opts?.containsKey(ContentResolver.EXTRA_SIZE)==true)
                signal?.throwIfCanceled()
                calls.incrementAndGet()
                val file=selected.get()
                return AssetFileDescriptor(ParcelFileDescriptor.open(file,ParcelFileDescriptor.MODE_READ_ONLY),0,file.length())
            }
            override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor=error("No original file read")
            override fun insert(uri:Uri,values:ContentValues?)=error("Unexpected insert")
            override fun update(uri:Uri,values:ContentValues?,selection:String?,selectionArgs:Array<out String>?)=error("Unexpected update")
            override fun delete(uri:Uri,selection:String?,selectionArgs:Array<out String>?)=error("Unexpected delete")
        }
        provider.attachInfo(app,ProviderInfo().apply{this.authority=authority})
        ShadowContentResolver.registerProviderInternal(authority,provider)
        val scope=CoroutineScope(SupervisorJob()+Dispatchers.Main)
        val loader=Thumbnails(app,scope)
        val row=RemoteEntry(uri,"original.png",false,1024,"image/png",Doc.FLAG_SUPPORTS_THUMBNAIL,modifiedMillis=1000)
        fun bind(entry:RemoteEntry):Bitmap {
            val view=ImageView(app)
            loader.bind(view,remote=entry)
            val end=System.nanoTime()+5_000_000_000L
            while(System.nanoTime()<end){
                main.idle()
                (view.drawable as? BitmapDrawable)?.let{return it.bitmap}
                Thread.sleep(5)
            }
            error("Actual thumbnail did not render")
        }
        try {
            val first=bind(row)
            assertEquals(Color.RED,first.getPixel(0,0));assertEquals(1,calls.get())
            selected.set(blue)
            assertSame(first,bind(row));assertEquals(1,calls.get())
            val changed=bind(row.copy(modifiedMillis=2000))
            assertEquals(Color.BLUE,changed.getPixel(0,0));assertEquals(2,calls.get())
            assertNotSame(first,changed)
            selected.set(green)
            val unknown=bind(row.copy(modifiedMillis=null))
            assertEquals(Color.GREEN,unknown.getPixel(0,0));assertEquals(3,calls.get())
            selected.set(red)
            assertSame(unknown,bind(row.copy(modifiedMillis=null)))
            assertSame(unknown,bind(row.copy(modifiedMillis=0)))
            assertEquals(3,calls.get())
        } finally {loader.invalidate();scope.cancel();dir.deleteRecursively()}
    }
}
