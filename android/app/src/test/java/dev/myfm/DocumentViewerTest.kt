package dev.myfm

import android.app.Activity
import android.content.*
import android.content.pm.ProviderInfo
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import java.util.concurrent.CopyOnWriteArrayList
import org.robolectric.shadows.ShadowContentResolver
import android.graphics.*
import android.net.Uri
import android.os.*
import android.view.*
import android.widget.EditText
import androidx.core.view.descendants
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.*
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import java.io.File
import java.nio.file.Files
import java.time.Duration

// Host libandroid_runtime cannot open a kernel Android image FD. Substitute
// only that source adapter. Decode, bounds, gestures and drawing stay native.
@org.robolectric.annotation.Implements(className="android.graphics.ImageDecoder\$FileSource",isInAndroidSdk=false)
class HostImageSource {
    @org.robolectric.annotation.RealObject lateinit var source:ImageDecoder.Source
    @org.robolectric.annotation.Implementation
    fun createImageDecoder(preferAnimation:Boolean):ImageDecoder {
        val file=source.javaClass.getDeclaredField("mFile").apply{isAccessible=true}.get(source) as File
        val bytes=ImageDecoder.createSource(java.nio.ByteBuffer.wrap(file.readBytes()))
        return bytes.javaClass.getDeclaredMethod("createImageDecoder",Boolean::class.javaPrimitiveType)
            .apply{isAccessible=true}.invoke(bytes,preferAnimation) as ImageDecoder
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi")
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class DocumentViewerTest {
    private val app=RuntimeEnvironment.getApplication()
    private val main=Shadows.shadowOf(Looper.getMainLooper())
    private fun waitFor(label:String,ok:()->Boolean){
        val end=System.nanoTime()+7_000_000_000L
        while(System.nanoTime()<end){main.idleFor(Duration.ofMillis(25));if(ok())return;Thread.sleep(10)}
        error("Timed out: $label")
    }
    private fun Activity.views()=findViewById<ViewGroup>(android.R.id.content).descendants
    private fun Activity.control(name:String)=views().firstOrNull{it.contentDescription==name}
    private fun viewer(file:File,kind:String,edit:Boolean=true)=Robolectric.buildActivity(DocumentViewer::class.java,
        Intent(app,DocumentViewer::class.java).setDataAndType(Uri.fromFile(file),if(kind=="text")"text/plain" else "image/png")
            .putExtra("kind",kind).putExtra("name",file.name).putExtra("editable",edit)).setup()

    @Test fun largeImageRegionClipsToOwnedPixelsAndKeepsScale(){
        assertEquals(Rect(0,0,512,512),ImageRegion.sourceRect(PageCrop(0,0f,0f,12288f,1024,1024),6144,3072))
        assertEquals(Rect(5632,2560,6144,3072),ImageRegion.sourceRect(PageCrop(0,-11264f,-5120f,12288f,1024,1024),6144,3072))
        assertEquals(Rect(0,0,600,300),ImageRegion.sourceRect(PageCrop(0,0f,50f,600f,600,400),600,300))
    }

    @Test fun actualEditorSaveCancelPickerAndDirtyBack() {
        val file=File.createTempFile("owned",".txt",app.cacheDir).apply{writeText("hello\r\nworld")}
        val controller=viewer(file,"text")
        val a=controller.get()
        try {
            waitFor("editor"){a.control("Document text")!=null}
            val edit=a.control("Document text") as EditText
            assertEquals("hello\r\nworld",edit.text.toString())
            edit.setSelection(0,5)
            assertTrue(edit.onTextContextMenuItem(android.R.id.copy))
            assertEquals("hello",a.getSystemService(ClipboardManager::class.java).primaryClip!!.getItemAt(0).text.toString())
            edit.setSelection(edit.length())
            assertFalse(a.control("Save")!!.isEnabled)
            edit.append(" 雪")
            assertTrue(a.control("Save as")!!.performClick())
            val shadow=Shadows.shadowOf(a)
            val launched=shadow.nextStartedActivityForResult
            assertEquals(Intent.ACTION_CREATE_DOCUMENT,launched.intent.action)
            shadow.receiveResult(launched.intent,Activity.RESULT_CANCELED,null)
            main.idle()
            assertEquals("hello\r\nworld",file.readText())
            assertTrue(a.control("Save")!!.performClick())
            waitFor("verified save"){file.readText().endsWith(" 雪") && a.control("Save as")!!.isEnabled}
            assertEquals("hello\r\nworld 雪",file.readText())
            edit.append(" unsaved")
            a.onBackPressedDispatcher.onBackPressed()
            assertFalse(a.isFinishing)
            val dialog=org.robolectric.shadows.ShadowAlertDialog.getLatestAlertDialog()
            dialog.getButton(android.content.DialogInterface.BUTTON_NEGATIVE).performClick()
            main.idle()
            assertFalse(a.isFinishing)
            assertTrue(edit.text.endsWith("unsaved"))
        } finally {controller.pause().stop().destroy();file.delete()}
    }

    @Test fun readOnlyOriginDoesNotOfferOverwriteAndLargeFileCannotBeSaved() {
        val file=File.createTempFile("owned",".txt",app.cacheDir).apply{writeText("read only")}
        val controller=viewer(file,"text",false)
        try {
            val a=controller.get()
            waitFor("copy only"){a.control("Save as")!=null}
            assertNull(a.control("Save"))
        } finally {controller.pause().stop().destroy()}
        file.writeBytes(ByteArray(EditedText.LIMIT+1){65})
        val large=viewer(file,"text")
        try {
            val a=large.get()
            waitFor("oversize"){a.control("Retry")!=null}
            assertNull(a.control("Document text"));assertNull(a.control("Save"))
            file.writeText("retry")
            assertTrue(a.control("Retry")!!.performClick())
            waitFor("successful retry"){a.control("Document text")!=null}
        } finally {large.pause().stop().destroy();file.delete()}
    }

    @Config(shadows=[HostImageSource::class])
    @Test fun actualImageReentryZoomFitAndPan() {
        val file=File.createTempFile("owned",".png",app.cacheDir)
        val image=Bitmap.createBitmap(900,450,Bitmap.Config.ARGB_8888)
        image.eraseColor(Color.BLUE)
        file.outputStream().use { check(image.compress(Bitmap.CompressFormat.PNG,100,it)) }
        image.recycle()
        try {
            repeat(2){
                val controller=viewer(file,"image")
                val a=controller.get()
                try {
                    waitFor("decoded image"){
                        if(a.control("Retry")!=null)error(a.views().filterIsInstance<android.widget.TextView>().map{it.text}.toList().toString())
                        a.views().filterIsInstance<DocumentSurface>().any()
                    }
                    val surface=a.views().filterIsInstance<DocumentSurface>().single()
                    waitFor("layout"){surface.width>0}
                    assertEquals(.5f,surface.window.aspect(0),.001f)
                    assertTrue(a.control("Zoom in")!!.performClick())
                    assertTrue(surface.window.zoom>1f)
                    val t=SystemClock.uptimeMillis()
                    fun touch(action:Int,x:Float,dt:Long){
                        val e=MotionEvent.obtain(t,t+dt,action,x,200f,0)
                        try { assertTrue(surface.dispatchTouchEvent(e)) } finally {e.recycle()}
                    }
                    val before=surface.window.left
                    touch(MotionEvent.ACTION_DOWN,250f,0)
                    touch(MotionEvent.ACTION_MOVE,80f,35)
                    touch(MotionEvent.ACTION_UP,80f,70)
                    assertTrue(surface.window.left<before)
                    assertTrue(a.control("Fit image")!!.performClick())
                    assertEquals(1f,surface.window.zoom,0f)
                    val pointers=Array(2){i->MotionEvent.PointerProperties().apply{id=i;toolType=MotionEvent.TOOL_TYPE_FINGER}}
                    fun pinch(action:Int,count:Int,dist:Float,dt:Long){
                        val coords=Array(2){i->MotionEvent.PointerCoords().apply {
                            x=180f+if(i==0)-dist else dist;y=240f;pressure=1f;size=1f
                        }}
                        val e=MotionEvent.obtain(t+800,t+800+dt,action,count,pointers,coords,0,0,1f,1f,0,0,InputDevice.SOURCE_TOUCHSCREEN,0)
                        try { assertTrue(surface.dispatchTouchEvent(e)) } finally {e.recycle()}
                    }
                    pinch(MotionEvent.ACTION_DOWN,1,40f,0)
                    pinch(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,40f,15)
                    for(i in 1..6)pinch(MotionEvent.ACTION_MOVE,2,40f+18*i,15L+i*20L)
                    pinch(MotionEvent.ACTION_CANCEL,2,148f,160)
                    assertTrue("Pinch must magnify",surface.window.zoom>1f)
                    assertTrue(a.control("Close")!!.performClick());assertTrue(a.isFinishing)
                } finally {controller.pause().stop().destroy()}
            }
        } finally {file.delete()}
    }

    @Test fun contentUriSaveAsWritesOnlyTheNewDocumentAndVerifiesBytes(){
        val dir=Files.createTempDirectory(app.cacheDir.toPath(),"owned-editor").toFile()
        val original=dir.resolve("original").apply { writeText("owned") }
        val copy=dir.resolve("copy").apply { createNewFile() }
        val source=Uri.parse("content://myfm.owned/original")
        val target=Uri.parse("content://myfm.owned/copy")
        val writes=CopyOnWriteArrayList<Uri>()
        val provider=object:ContentProvider(){
            override fun onCreate()=true
            override fun getType(uri:Uri)="text/plain"
            override fun query(uri:Uri,p:Array<out String>?,s:String?,args:Array<out String>?,sort:String?)=error("unexpected query")
            override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor {
                if(mode!="r")writes.add(uri)
                val file=when(uri){source->original;target->copy;else->error("unexpected URI")}
                return ParcelFileDescriptor.open(file,ParcelFileDescriptor.parseMode(mode))
            }
            override fun insert(uri:Uri,v:ContentValues?)=error("unexpected insert")
            override fun update(uri:Uri,v:ContentValues?,s:String?,args:Array<out String>?)=error("unexpected update")
            override fun delete(uri:Uri,s:String?,args:Array<out String>?)=error("unexpected delete")
        }
        provider.attachInfo(app,ProviderInfo().apply{authority="myfm.owned"})
        ShadowContentResolver.registerProviderInternal("myfm.owned",provider)
        val launch=Intent(app,DocumentViewer::class.java).setDataAndType(source,"text/plain")
            .putExtra("kind","text").putExtra("name","original.txt")
        val controller=Robolectric.buildActivity(DocumentViewer::class.java,launch).setup()
        val a=controller.get()
        try {
            waitFor("content read"){a.control("Document text")!=null}
            val text=a.control("Document text") as EditText
            text.append(" suffix")
            assertNull(a.control("Save"))
            val shadow=Shadows.shadowOf(a)
            fun deliver(uri:Uri) {
                assertTrue(a.control("Save as")!!.performClick())
                shadow.receiveResult(shadow.nextStartedActivityForResult.intent,Activity.RESULT_OK,Intent().setData(uri))
                main.idle()
                waitFor("save result"){a.control("Save as")!!.isEnabled}
            }
            deliver(source)
            assertTrue(writes.isEmpty())
            copy.writeText("occupied")
            deliver(target)
            assertTrue(writes.isEmpty());assertEquals("occupied",copy.readText())
            copy.writeText("")
            deliver(target)
            assertEquals(listOf(target),writes)
            assertEquals("owned suffix",copy.readText())
            assertEquals("owned",original.readText())
            assertEquals(target,a.intent.data)
        }finally{controller.pause().stop().destroy();dir.deleteRecursively()}
    }

    @Test fun continuousPagePixelsLazyJumpAndZoomRerender(){
        val host=Robolectric.buildActivity(androidx.activity.ComponentActivity::class.java).setup()
        val calls=CopyOnWriteArrayList<Pair<Int,Int>>()
        val pages=object:PageSource {
            override val count=10000
            override fun render(index:Int,desired:Int):RasterPage {
                calls.add(index to desired)
                val bitmap=Bitmap.createBitmap(desired,desired,Bitmap.Config.ARGB_8888)
                bitmap.eraseColor(if(index%2==0)Color.RED else Color.BLUE)
                return RasterPage(bitmap,100,100)
            }
        }
        val a=host.get()
        val surface=DocumentSurface(a,a.lifecycleScope,Dispatchers.IO.limitedParallelism(1),pages,null,{},{_,_,_->},{throw it})
        val frame=Bitmap.createBitmap(240,430,Bitmap.Config.ARGB_8888)
        val canvas=Canvas(frame)
        try {
            surface.layout(0,0,240,430)
            waitFor("two visible pages"){surface.draw(canvas);frame.getPixel(100,20)==Color.RED && frame.getPixel(100,400)==Color.BLUE}
            assertEquals(listOf(0,1),calls.map{it.first})
            surface.jump(8500)
            waitFor("direct jump"){surface.draw(canvas);surface.window.measured(8500)}
            assertFalse(calls.any{it.first in 2..8499})
            surface.scale(3f,0f,0f)
            waitFor("sharper PDF"){surface.draw(canvas);calls.any{it.first==8500 && it.second==720}}
            assertTrue(calls.size<=5)
            surface.close()
            val total=calls.size
            surface.jump(1600);surface.draw(canvas);main.idle()
            assertEquals(total,calls.size)
        }finally{surface.close();host.pause().stop().destroy()}
    }
}
