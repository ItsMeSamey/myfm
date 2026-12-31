package dev.myfm

import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.graphics.*
import android.graphics.pdf.PdfRenderer
import android.graphics.pdf.models.selection.SelectionBoundary
import android.view.*
import android.widget.*
import androidx.annotation.RequiresApi
import kotlinx.coroutines.*
import kotlin.math.roundToInt

internal data class PagePoint(val index:Int,val x:Float,val y:Float)

/** Renderer calls share the raster worker. A later gesture always owns the
 * result, even if a previous native selectContent call is still returning. */
@RequiresApi(35)
internal class PdfText(
    private val view:DocumentSurface,private val pdf:PdfRenderer,
    private val scope:CoroutineScope,private val worker:CoroutineDispatcher
){
    private data class Range(val page:Int,val text:String,val boxes:List<RectF>)
    private var start:PagePoint?=null
    private var selection:Range?=null
    private var task:Job?=null
    private var menu:ActionMode?=null
    private val anchor=Rect()
    private val highlight=Paint().apply{color=0x663A8BFF}
    private val context get()=view.context

    fun clear():Boolean {
        val active=start!=null || menu!=null || selection!=null || task?.isActive==true
        start=null
        task?.cancel();task=null
        menu?.finish();menu=null
        selection=null
        if(active)view.invalidate()
        return active
    }

    fun begin(x:Float,y:Float){
        clear()
        start=view.pagePoint(x,y) ?: return
        view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
        update(x,y,false)
    }

    fun handle(event:MotionEvent):Boolean {
        if(event.actionMasked==MotionEvent.ACTION_DOWN || event.pointerCount>1 ||
            event.actionMasked==MotionEvent.ACTION_CANCEL){clear();return false}
        if(start==null)return false
        val release=event.actionMasked==MotionEvent.ACTION_UP
        if(release || event.actionMasked==MotionEvent.ACTION_MOVE)update(event.x,event.y,release)
        return true
    }

    private fun update(x:Float,y:Float,release:Boolean){
        val first=start ?: return
        val last=view.pagePoint(x,y,first.index) ?: first
        task?.cancel()
        if(release)start=null
        task=scope.launch {
            try {
                if(!release)delay(28)
                val range=withContext(worker){
                    pdf.openPage(first.index).use { page ->
                        fun boundary(p:PagePoint)=SelectionBoundary(Point(
                            (p.x*page.width).roundToInt().coerceIn(0,page.width-1),
                            (p.y*page.height).roundToInt().coerceIn(0,page.height-1)))
                        val parts=page.selectContent(boundary(first),boundary(last))?.selectedTextContents.orEmpty()
                        Range(first.index,parts.joinToString("\n"){it.text},
                            parts.flatMap { item->item.bounds.map { r->
                                RectF(r.left/page.width,r.top/page.height,r.right/page.width,r.bottom/page.height)
                            } })
                    }
                }
                selection=range
                view.invalidate()
                if(release){
                    if(range.text.isBlank())showPage(first.index)
                    else {
                        anchor.set(x.toInt(),y.toInt(),x.toInt()+1,y.toInt()+1)
                        menu=view.startActionMode(actions,ActionMode.TYPE_FLOATING)
                        if(menu==null)showPage(first.index)
                    }
                }
            }catch(e:CancellationException){throw e}
            catch(_:Exception){if(release)showPage(first.index)}
        }
    }

    fun draw(canvas:Canvas,index:Int,rect:RectF){
        val range=selection?.takeIf{it.page==index} ?: return
        for(r in range.boxes)canvas.drawRect(rect.left+r.left*rect.width(),rect.top+r.top*rect.height(),
            rect.left+r.right*rect.width(),rect.top+r.bottom*rect.height(),highlight)
    }

    private val actions=object:ActionMode.Callback2(){
        override fun onCreateActionMode(mode:ActionMode,m:Menu):Boolean {
            m.add(0,1,0,android.R.string.copy).setShowAsAction(MenuItem.SHOW_AS_ACTION_ALWAYS)
            m.add(0,2,1,"Page text")
            return true
        }
        override fun onPrepareActionMode(mode:ActionMode,m:Menu)=false
        override fun onGetContentRect(mode:ActionMode,v:View,r:Rect){r.set(anchor)}
        override fun onActionItemClicked(mode:ActionMode,item:MenuItem):Boolean {
            val range=selection ?: return false
            if(item.itemId==1)context.getSystemService(ClipboardManager::class.java)
                .setPrimaryClip(ClipData.newPlainText("PDF",range.text))
            mode.finish()
            if(item.itemId==2)showPage(range.page)
            return true
        }
        override fun onDestroyActionMode(mode:ActionMode){
            if(menu===mode){selection=null;menu=null;view.invalidate()}
        }
    }

    fun showPage(index:Int){
        clear()
        val panel=TextView(context).apply{
            textSize=16f
            val pad=(20*resources.displayMetrics.density).roundToInt()
            setPadding(pad,pad/2,pad,pad)
            setTextIsSelectable(true)
        }
        val body=FrameLayout(context)
        val progress=ProgressBar(context)
        body.addView(progress)
        val dialog=AlertDialog.Builder(context).setTitle("Page ${index+1}")
            .setView(body).setPositiveButton(android.R.string.ok,null).show()
        val request=scope.launch {
            try {
                val value=withContext(worker){pdf.openPage(index).use { p->p.textContents.joinToString("\n"){it.text} }}
                panel.text=value.ifBlank { "No selectable text on this page" }
            }catch(e:CancellationException){throw e}
            catch(_:Exception){panel.text="Cannot read page text"}
            body.removeAllViews()
            body.addView(ScrollView(context).apply { addView(panel) })
        }
        task=request
        dialog.setOnDismissListener { request.cancel() }
    }
}
