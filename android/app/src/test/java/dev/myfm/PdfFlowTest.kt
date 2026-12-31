package dev.myfm

import android.content.*
import android.content.pm.ProviderInfo
import android.graphics.*
import android.graphics.pdf.PdfRenderer
import android.net.Uri
import android.os.*
import android.system.*
import android.view.ViewGroup
import androidx.core.view.descendants
import org.junit.*
import org.junit.Assert.*
import org.junit.runner.RunWith
import org.robolectric.*
import org.robolectric.annotation.*
import org.robolectric.shadow.api.Shadow
import org.robolectric.shadows.ShadowContentResolver
import java.io.*
import java.nio.file.Files
import java.time.Duration
import java.util.concurrent.CopyOnWriteArrayList

// Linux only. Bridge the two unavailable Android native calls to real
// seekable/FIFO descriptors and Poppler. Never package this in MyFm.
@Implements(Os::class)
class HostSeek {
    companion object {
        @JvmStatic @Implementation fun lseek(fd:FileDescriptor,offset:Long,whence:Int):Long {
            check(whence==OsConstants.SEEK_SET)
            try {return FileInputStream(fd).channel.position(offset).position()}
            catch(e:IOException){throw ErrnoException("seek",OsConstants.ESPIPE,e)}
        }
    }
}

@Implements(PdfRenderer::class)
class HostRenderer {
    private lateinit var fd:ParcelFileDescriptor
    private lateinit var pages:List<Bitmap>
    private lateinit var text:List<String>
    @Implementation fun __constructor__(descriptor:ParcelFileDescriptor) {
        fd=descriptor
        check(FileInputStream(fd.fileDescriptor).channel.position()==0L)
        val folder=Files.createTempDirectory("myfm-render").toFile()
        try {
            val input=folder.resolve("file.pdf")
            input.outputStream().use { FileInputStream(fd.fileDescriptor).copyTo(it) }
            val extract=ProcessBuilder("/usr/bin/pdftotext",input.path,"-").start()
            text=extract.inputStream.bufferedReader().use { it.readText() }.split('\u000c')
            check(extract.waitFor()==0)
            val out=folder.resolve("page")
            val process=ProcessBuilder("/usr/bin/pdftoppm","-r","72","-png",input.path,out.path).start()
            check(process.waitFor()==0)
            pages=folder.listFiles()!!.filter{it.extension=="png"}.sorted().map {
                val bytes=it.readBytes()
                requireNotNull(BitmapFactory.decodeByteArray(bytes,0,bytes.size))
            }
        } finally {folder.deleteRecursively()}
    }
    @Implementation fun getPageCount()=pages.size
    @Implementation fun openPage(index:Int):PdfRenderer.Page =
        Shadow.newInstanceOf(PdfRenderer.Page::class.java).also {Shadow.extract<HostPage>(it).apply {image=pages[index];value=text[index]}}
    @Implementation fun close(){fd.close()}
}

@Implements(PdfRenderer.Page::class)
class HostPage {
    lateinit var image:Bitmap
    lateinit var value:String
    @Implementation fun getTextContents()=listOf(android.graphics.pdf.content.PdfPageTextContent(value))
    @Implementation fun getWidth()=image.width
    @Implementation fun getHeight()=image.height
    @Implementation fun close()=Unit
    @Implementation fun render(bitmap:Bitmap,clip:Rect?,transform:Matrix,mode:Int) {
        check(clip==null && mode==PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
        Canvas(bitmap).drawBitmap(image,transform,Paint(Paint.FILTER_BITMAP_FLAG))
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi",shadows=[HostSeek::class,HostRenderer::class,HostPage::class])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class PdfFlowTest {
    private val app=RuntimeEnvironment.getApplication()
    private val main=Shadows.shadowOf(Looper.getMainLooper())
    private fun await(label:String,condition:()->Boolean){
        val until=System.nanoTime()+8_000_000_000L
        while(System.nanoTime()<until){
            main.idleFor(Duration.ofMillis(30))
            if(condition())return
            Thread.sleep(10)
        }
        error("Timed out: $label")
    }
    @Test fun stagedBytesAreBoundedAndCancelledBeforePublication(){
        val bytes=ByteArray(65537)
        val out=ByteArrayOutputStream()
        assertThrows(IllegalStateException::class.java){PdfInput.copy(bytes.inputStream(),out,CancellationSignal(),65536)}
        assertEquals(65536,out.size())
        val cancel=CancellationSignal()
        val stream=object:ByteArrayInputStream(bytes){
            override fun read(buffer:ByteArray,off:Int,len:Int):Int {
                cancel.cancel()
                return super.read(buffer,off,len)
            }
        }
        out.reset()
        assertThrows(OperationCanceledException::class.java){PdfInput.copy(stream,out,cancel)}
        assertEquals(0,out.size())
    }
    @Test fun samePdfAcrossLocalSeekableAndReadOnlyPipe() {
        Assume.assumeTrue(File("/usr/bin/pdftoppm").canExecute() && File("/usr/bin/mkfifo").canExecute() && File("/usr/bin/pdftotext").canExecute())
        val dir=Files.createTempDirectory(app.cacheDir.toPath(),"owned-book").toFile()
        val input=dir.resolve("asymmetric.pdf")
        input.writeBytes(requireNotNull(javaClass.getResourceAsStream("/asymmetric.pdf")).use { it.readBytes() })
        val pipe=dir.resolve("stream")
        check(ProcessBuilder("/usr/bin/mkfifo",pipe.path).start().waitFor()==0)
        val opens=CopyOnWriteArrayList<String>()
        val provider=object:ContentProvider(){
            override fun onCreate()=true
            override fun getType(uri:Uri)="application/pdf"
            override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor{
                check(mode=="r")
                opens.add(requireNotNull(uri.path))
                if(uri.path=="/pipe"){
                    kotlin.concurrent.thread(isDaemon=true){pipe.outputStream().use {it.write(input.readBytes())}}
                    return ParcelFileDescriptor.open(pipe,ParcelFileDescriptor.MODE_READ_ONLY)
                }
                return ParcelFileDescriptor.open(input,ParcelFileDescriptor.MODE_READ_ONLY)
            }
            override fun query(u:Uri,p:Array<out String>?,s:String?,a:Array<out String>?,o:String?)=null
            override fun insert(u:Uri,v:ContentValues?)=error("read only")
            override fun update(u:Uri,v:ContentValues?,s:String?,a:Array<out String>?)=error("read only")
            override fun delete(u:Uri,s:String?,a:Array<out String>?)=error("read only")
        }
        provider.attachInfo(app,ProviderInfo().apply{authority="myfm.pdf"})
        ShadowContentResolver.registerProviderInternal("myfm.pdf",provider)
        try {
            for(uri in listOf(Uri.fromFile(input),Uri.parse("content://myfm.pdf/seek"),Uri.parse("content://myfm.pdf/pipe"))){
                val browser=Robolectric.buildActivity(MainActivity::class.java).setup()
                val request=try {
                    check(Preview.document(browser.get(),uri,input.name,"application/pdf"))
                    Shadows.shadowOf(browser.get()).nextStartedActivityForResult.intent
                } finally {browser.pause().stop().destroy()}
                assertEquals(DocumentViewer::class.java.name,request.component!!.className)
                val host=Robolectric.buildActivity(DocumentViewer::class.java,request).setup()
                val a=host.get()
                fun views()=a.findViewById<ViewGroup>(android.R.id.content).descendants
                val frame=Bitmap.createBitmap(360,800,Bitmap.Config.ARGB_8888)
                try {
                    lateinit var surface:DocumentSurface
                    await("first render $uri"){
                        if(views().any{it.contentDescription=="Retry"})error(views().filterIsInstance<android.widget.TextView>().map{it.text}.toList().toString())
                        val v=views().filterIsInstance<DocumentSurface>().firstOrNull() ?: return@await false
                        surface=v
                        if(v.width==0)return@await false
                        v.draw(Canvas(frame))
                        v.window.measured(0) && v.window.measured(1)
                    }
                    assertEquals(2,surface.window.pages)
                    assertEquals(640/420f,surface.window.aspect(0),.001f)
                    assertEquals(360/640f,surface.window.aspect(1),.001f)
                    surface.draw(Canvas(frame))
                    val center=frame.getPixel(180,274)
                    assertTrue("blue square $uri",Color.blue(center)>Color.red(center)+80)
                    if(uri.scheme=="file"){
                        assertTrue(views().first{it.contentDescription=="Select page text"}.performClick())
                        val dialog=org.robolectric.shadows.ShadowAlertDialog.getLatestAlertDialog()
                        await("selectable PDF text"){
                            dialog.window!!.decorView.let{it as ViewGroup}.descendants.filterIsInstance<android.widget.TextView>()
                                .any { it.isTextSelectable && it.text.contains("MyFm 1 of 2") }
                        }
                        dialog.dismiss();main.idle()
                    }
                    assertTrue(views().first{it.contentDescription=="Next page"}.performClick())
                    surface.draw(Canvas(frame))
                    assertTrue(surface.contentDescription.toString().startsWith("Page 2 of 2"))
                    assertTrue(views().first{it.contentDescription=="Close"}.performClick())
                    println("PDF_FLOW ${uri.scheme} ${uri.lastPathSegment} width=${surface.width} size=${input.length()}")
                } finally {frame.recycle();host.pause().stop().destroy()}
                assertFalse(app.cacheDir.listFiles()!!.any { it.name.startsWith("page-") })
            }
            assertEquals(listOf("/seek","/pipe"),opens)
        } finally { dir.deleteRecursively() }
    }
}
