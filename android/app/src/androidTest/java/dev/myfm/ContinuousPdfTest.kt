package dev.myfm

import android.content.Intent
import android.graphics.*
import android.graphics.pdf.PdfDocument
import android.net.Uri
import android.os.SystemClock
import android.view.*
import android.view.inspector.WindowInspector
import androidx.core.view.descendants
import androidx.test.filters.SdkSuppress
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Test
import java.io.File
import kotlin.math.*

/** Run only against a disposable debug profile. Exercises the actual app
 * launch path, Android PdfRenderer, pointer dispatch and the composed frame. */
@SdkSuppress(minSdkVersion=29)
class ContinuousPdfTest {
    private val runner=InstrumentationRegistry.getInstrumentation()
    private fun waitFor(label:String,ready:()->Boolean){
        val end=SystemClock.uptimeMillis()+10000
        while(SystemClock.uptimeMillis()<end){
            var ok=false
            runner.runOnMainSync {ok=ready()}
            if(ok)return
            SystemClock.sleep(32)
        }
        error("Timed out: $label")
    }
    private fun views()=WindowInspector.getGlobalWindowViews().filterIsInstance<ViewGroup>()
        .flatMap { it.descendants.toList() }.filter { it.isShown }
    private fun touches(view:View,pinch:Boolean){
        val pos=IntArray(2)
        runner.runOnMainSync {view.getLocationOnScreen(pos)}
        val w=view.width.toFloat()
        val x=pos[0]+w/2
        val y=pos[1]+view.height*.36f
        val fingers=Array(2){i->MotionEvent.PointerProperties().apply{id=i;toolType=MotionEvent.TOOL_TYPE_FINGER}}
        val t=SystemClock.uptimeMillis()
        fun send(action:Int,n:Int,fraction:Float){
            val coords=Array(2){i->MotionEvent.PointerCoords().apply{
                this.x=x+w*fraction*(if(i==0)-1 else 1)
                this.y=y;pressure=1f;size=1f
            }}
            val event=MotionEvent.obtain(t,SystemClock.uptimeMillis(),action,n,fingers,coords,0,0,1f,1f,0,0,InputDevice.SOURCE_TOUCHSCREEN,0)
            try {runner.sendPointerSync(event)} finally {event.recycle()}
            SystemClock.sleep(22)
        }
        send(MotionEvent.ACTION_DOWN,1,.055f)
        if(pinch)send(MotionEvent.ACTION_POINTER_DOWN or 256,2,.055f)
        for(i in 1..16)send(MotionEvent.ACTION_MOVE,if(pinch)2 else 1,.055f+i*(if(pinch).024f else .010f))
        if(pinch)send(MotionEvent.ACTION_POINTER_UP or 256,2,.439f)
        SystemClock.sleep(110)
        send(MotionEvent.ACTION_UP,1,if(pinch).439f else .215f)
    }

    @Test fun localSeekableAndPipeResolveFineDetailAfterPinchAndPan(){
        val app=runner.targetContext
        val file=File(app.cacheDir,"myfm-owned-asymmetric.pdf")
        check(file.createNewFile())
        val main=runner.startActivitySync(Intent(app,MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
        try {
            val pdf=PdfDocument()
            try {
                for (i in 0..1){
                    val page=pdf.startPage(PdfDocument.PageInfo.Builder(if(i==0)600 else 900,if(i==0)900 else 450,i+1).create())
                    val c=page.canvas
                    c.drawColor(if(i==0)Color.WHITE else Color.BLUE)
                    if(i==0){
                        val ink=Paint().apply { color=Color.BLACK }
                        // Sub-point stripe pairs are below full-page raster resolution.
                        for(k in 0 until 1200)c.drawRect(k*.5f,0f,k*.5f+.25f,900f,ink)
                        ink.color=Color.RED;c.drawRect(0f,0f,120f,80f,ink)
                    }
                    pdf.finishPage(page)
                }
                file.outputStream().use(pdf::writeTo)
            } finally { pdf.close() }
            for(route in listOf("local","seek","pipe")){
                waitFor("browser resumed"){main.hasWindowFocus()}
                runner.runOnMainSync {
                    if(route=="local")Preview.open(main,file)
                    else check(Preview.document(main,Uri.parse("content://dev.myfm.viewerfixture/$route"),file.name,"application/pdf"))
                }
                lateinit var view:DocumentSurface
                waitFor("$route first page"){
                    val v=views().filterIsInstance<DocumentSurface>().firstOrNull() ?: return@waitFor false
                    view=v
                    v.window.measured(0) && v.window.pages==2 && v.window.aspect(0)==1.5f && v.hasWindowFocus()
                }
                val detail=DocumentSurface::class.java.getDeclaredField("detail").apply{isAccessible=true}
                touches(view,true)
                waitFor("$route native detail"){view.window.zoom>1.5f && detail.get(view)!=null}
                val before=detail.get(view)
                val left=view.window.left
                touches(view,false)
                waitFor("$route panned detail"){view.window.left<left && detail.get(view)!=null && detail.get(view)!==before}
                runner.runOnMainSync {
                    val frame=Bitmap.createBitmap(view.width,view.height,Bitmap.Config.ARGB_8888)
                    view.draw(Canvas(frame))
                    val values=(0 until view.width).map{Color.red(frame.getPixel(it,view.height/3))}
                    val transitions=values.zipWithNext().count{(a,b)->(a>=128)!=(b>=128)}
                    check(transitions>=20 && values.max()-values.min()>120){"$route missing fine detail: $transitions"}
                    frame.recycle()
                    check(views().first{it.contentDescription=="Fit page"}.performClick())
                }
                runner.waitForIdleSync()
                runner.runOnMainSync {check(views().first{it.contentDescription=="Next page"}.performClick())}
                waitFor("$route second page"){view.window.measured(1) && view.window.aspect(1)==.5f}
                runner.runOnMainSync {check(views().first{it.contentDescription=="Close"}.performClick())}
                waitFor("viewer retired"){!view.isAttachedToWindow}
            }
        } finally {
            runner.runOnMainSync{main.finish()}
            file.delete()
        }
    }
}
