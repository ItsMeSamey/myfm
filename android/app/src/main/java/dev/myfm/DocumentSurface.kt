package dev.myfm

import android.content.Context
import android.graphics.*
import android.graphics.drawable.Animatable
import android.graphics.drawable.Drawable
import android.graphics.pdf.PdfRenderer
import android.os.Build
import android.util.LruCache
import android.view.*
import android.widget.OverScroller
import kotlinx.coroutines.*
import kotlin.math.*

internal class PageWindow(val pages: Int, val image: Boolean, val gap: Float) {
    init { require(pages>0) }
    private val aspects = mutableMapOf<Int,Float>()
    var width = 1f
        private set
    var height = 1f
        private set
    var first = 0
        private set
    var top = 0f
        private set
    var left = 0f
        private set
    var zoom = 1f
        private set
    fun aspect(page:Int) = aspects[page] ?: 1.4142f
    fun measured(page:Int) = aspects.containsKey(page)
    val baseWidth get() = if (image) min(width,height/aspect(0)) else width
    val span get() = baseWidth * zoom
    fun pageHeight(i:Int) = span * aspect(i)
    fun measure(page:Int,w:Int,h:Int) {
        require(w>0 && h>0)
        aspects[page] = h.toFloat()/w
        constrain()
    }
    fun resize(w:Int,h:Int) {
        if(w<=0 || h<=0)return
        val cx=(width/2-left)/span
        val cy=(height/2-top)/span
        width=w.toFloat();height=h.toFloat()
        left=width/2-cx*span
        top=if (image || first!=0 || top!=0f) height/2-cy*span else 0f
        constrain()
    }
    fun jump(page:Int) {
        first=page.coerceIn(0,pages-1)
        top=0f
        constrain()
    }
    fun fit(index:Int=first) {
        first=index
        zoom=if(image)1f else (height/(width*aspect(first))).coerceIn(.01f,1f)
        top=0f;left=0f
        constrain()
    }
    fun scale(factor:Float,x:Float,y:Float) {
        if(!factor.isFinite() || factor<=0)return
        val old=zoom
        zoom=(old*factor).coerceIn(if(image)1f else min(.5f,zoom),8f)
        left=x-(x-left)*(zoom/old)
        top=y-(y-top)*(zoom/old)
        constrain()
    }
    fun pan(dx:Float,dy:Float) { left+=dx;top+=dy;constrain() }
    private fun constrain() {
        left=if(span<=width)(width-span)/2 else left.coerceIn(width-span,0f)
        if (image) {
            val h=pageHeight(0)
            top=if(h<=height)(height-h)/2 else top.coerceIn(height-h,0f)
            return
        }
        while(first<pages-1 && top+pageHeight(first)+gap<=0) {
            top+=pageHeight(first)+gap;first++
        }
        while(first>0 && top>0) { first--;top-=pageHeight(first)+gap }
        if(first==0) top=min(top,0f)
        var bottom=top+pageHeight(first)
        var last=first
        while(bottom<height && last<pages-1) bottom+=gap+pageHeight(++last)
        if(last==pages-1 && bottom<height) {
            top+=height-bottom
            while(first>0 && top>0) { first--;top-=pageHeight(first)+gap }
            if(first==0) top=min(top,0f)
        }
    }
}

internal data class RasterPage(val bitmap:Bitmap,val width:Int,val height:Int)
internal interface PageSource {
    val count:Int
    fun render(index:Int,desired:Int):RasterPage
}

internal data class PageCrop(val page:Int,val left:Float,val top:Float,val span:Float,val viewportWidth:Int,val viewportHeight:Int)

internal class PdfPages(private val pdf:PdfRenderer):PageSource {
    // At high zoom render only the visible portion at screen resolution.
    // A full oversized page would otherwise grow quadratically with zoom.
    fun detail(crop:PageCrop):Bitmap=pdf.openPage(crop.page).use { page ->
        val ratio=min(1f,sqrt(3_000_000f/crop.viewportWidth/crop.viewportHeight))
        val width=max(1,(crop.viewportWidth*ratio).roundToInt())
        val height=max(1,(crop.viewportHeight*ratio).roundToInt())
        val pixels=Bitmap.createBitmap(width,height,Bitmap.Config.ARGB_8888)
        pixels.eraseColor(Color.WHITE)
        val matrix=Matrix().apply {
            setScale(ratio*crop.span/page.width,ratio*crop.span/page.width)
            postTranslate(crop.left*ratio,crop.top*ratio)
        }
        page.render(pixels,null,matrix,PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
        pixels
    }

    override val count=pdf.pageCount
    override fun render(index:Int,desired:Int)=pdf.openPage(index).use { page ->
        val aspect=page.height.toFloat()/page.width
        val width=DocumentSurface.rasterWidth(desired,aspect)
        val height=(width*aspect).roundToInt().coerceIn(1,8192)
        val result=Bitmap.createBitmap(width,height,Bitmap.Config.ARGB_8888)
        result.eraseColor(Color.WHITE)
        val transform=Matrix().apply { setScale(width.toFloat()/page.width,height.toFloat()/page.height) }
        page.render(result,null,transform,PdfRenderer.Page.RENDER_MODE_FOR_DISPLAY)
        RasterPage(result,page.width,page.height)
    }
}

/** One serialized PdfRenderer. Only visible pages request raster work. */
internal class DocumentSurface(
    context:Context, private val scope:CoroutineScope, private val worker:CoroutineDispatcher,
    private val book:PageSource?, private val image:Drawable?,
    private val ready:()->Unit,
    private val changed:(Int,Int,Float)->Unit, private val failed:(Exception)->Unit
):View(context) {
    val window=PageWindow(book?.count ?: 1,image!=null,8*resources.displayMetrics.density)
    private val pages=object:LruCache<Int,Bitmap>(24*1024*1024) {
        override fun sizeOf(key:Int,value:Bitmap)=value.allocationByteCount
    }
    private val paint=Paint(Paint.FILTER_BITMAP_FLAG)
    private val paper=Paint().apply{color=Color.WHITE}
    private val rect=RectF()
    private var pending=false
    private var desiredCrop:PageCrop?=null
    var imageRegion:ImageRegion?=null
    private var detail:Bitmap?=null
    private var refining:Job?=null
    private fun refine(crop:PageCrop?) {
        if(crop==desiredCrop)return
        desiredCrop=crop
        detail=null
        refining?.cancel()
        if(crop!=null) refining=scope.launch {
            delay(140)
            try {
                val result=withContext(worker){if(book is PdfPages)book.detail(crop) else imageRegion?.render(crop)}
                if(!closed && desiredCrop==crop){detail=result;invalidate()}
            } catch(e:CancellationException){throw e}
            catch(_:Exception){ /* The full page remains available. */ }
        }
    }
    private var closed=false
    private var painted=false
    private val scroller=OverScroller(context)
    private var px=0
    private var py=0
    private var navigationTarget:Int?=null
    private var text:PdfText?=null
    @androidx.annotation.RequiresApi(35)
    fun enableSelection(pdf:PdfRenderer):PdfText = PdfText(this,pdf,scope,worker).also {text=it}
    fun clearSelection()=if(Build.VERSION.SDK_INT>=35)text?.clear()==true else false
    private var lastPage=-1
    private var lastPercent=-1
    private val pinch=ScaleGestureDetector(context,object:ScaleGestureDetector.SimpleOnScaleGestureListener(){
        override fun onScale(detector:ScaleGestureDetector):Boolean {
            scale(detector.scaleFactor,detector.focusX,detector.focusY)
            return true
        }
    })
    private val touch=GestureDetector(context,object:GestureDetector.SimpleOnGestureListener(){
        override fun onDown(e:MotionEvent):Boolean { scroller.forceFinished(true);return true }
        override fun onLongPress(e:MotionEvent){
            if(Build.VERSION.SDK_INT>=35 && !pinch.isInProgress)text?.begin(e.x,e.y)
        }
        override fun onScroll(a:MotionEvent?,b:MotionEvent,dx:Float,dy:Float):Boolean {
            if (!pinch.isInProgress) { window.pan(-dx,-dy);invalidate() }
            return true
        }
        override fun onDoubleTap(e:MotionEvent):Boolean {
            if(window.zoom>1.01f) fit() else scale(2.5f/window.zoom,e.x,e.y)
            return true
        }
        override fun onFling(a:MotionEvent?,b:MotionEvent,vx:Float,vy:Float):Boolean {
            px=0;py=0
            scroller.fling(0,0,vx.toInt(),vy.toInt(),-100000,100000,-100000,100000)
            postInvalidateOnAnimation()
            return true
        }
    })
    init {
        isFocusable=true
        image?.let {
            window.measure(0,it.intrinsicWidth,it.intrinsicHeight)
            it.callback=this
        }
    }
    override fun verifyDrawable(who:Drawable) = who===image || super.verifyDrawable(who)
    override fun onAttachedToWindow(){super.onAttachedToWindow();(image as? Animatable)?.start()}
    override fun onDetachedFromWindow(){(image as? Animatable)?.stop();super.onDetachedFromWindow()}
    fun close(){
        closed=true
        clearSelection()
        refine(null)
        (image as? Animatable)?.stop()
        image?.callback=null
        pages.evictAll()
        scroller.forceFinished(true)
    }
    override fun onSizeChanged(w:Int,h:Int,oldw:Int,oldh:Int){window.resize(w,h)}
    fun scale(factor:Float,x:Float=width/2f,y:Float=height/2f){
        clearSelection();navigationTarget=null
        scroller.forceFinished(true);window.scale(factor,x,y);invalidate()
    }
    fun fit(){
        scroller.forceFinished(true)
        clearSelection()
        navigationTarget=lastPage.takeIf{it>=0}
        window.fit(navigationTarget ?: window.first);invalidate()
    }
    fun jump(page:Int){
        clearSelection();scroller.forceFinished(true)
        navigationTarget=page.coerceIn(0,window.pages-1)
        window.jump(page);invalidate()
    }
    fun pagePoint(x:Float,y:Float,only:Int?=null):PagePoint? {
        val w=window
        var top=w.top
        for(i in w.first until w.pages){
            if(top>=height)break
            val h=w.pageHeight(i)
            if(i==only || only==null && y>=top && y<top+h && x>=w.left && x<w.left+w.span)
                return PagePoint(i,((x-w.left)/w.span).coerceIn(0f,1f),((y-top)/h).coerceIn(0f,1f))
            top+=h+w.gap
        }
        return null
    }
    override fun onTouchEvent(e:MotionEvent):Boolean {
        if(e.actionMasked==MotionEvent.ACTION_DOWN)navigationTarget=null
        if(Build.VERSION.SDK_INT>=35 && text?.handle(e)==true){
            if(e.actionMasked==MotionEvent.ACTION_UP) {
                val cancel=MotionEvent.obtain(e)
                cancel.action=MotionEvent.ACTION_CANCEL
                pinch.onTouchEvent(cancel);touch.onTouchEvent(cancel);cancel.recycle()
            }
            return true
        }
        pinch.onTouchEvent(e);touch.onTouchEvent(e)
        return true
    }
    override fun computeScroll(){
        if(scroller.computeScrollOffset()){
            window.pan((scroller.currX-px).toFloat(),(scroller.currY-py).toFloat())
            px=scroller.currX;py=scroller.currY
            postInvalidateOnAnimation()
        }
    }
    override fun onDraw(canvas:Canvas){
        if(closed)return
        val w=window
        var y=w.top
        var page=w.first
        var current=page
        var best=0f
        var crop:PageCrop?=null
        var targetVisible=false
        while(page<w.pages && y<height){
            val bottom=y+w.pageHeight(page)
            val visible=min(bottom,height.toFloat())-max(0f,y)
            if(visible>0 && page==navigationTarget)targetVisible=true
            if(visible>best){current=page;best=visible}
            rect.set(w.left,y,w.left+w.span,bottom)
            if(image!=null){
                image.setBounds(rect.left.roundToInt(),rect.top.roundToInt(),rect.right.roundToInt(),rect.bottom.roundToInt())
                if(imageRegion!=null && w.span>image.intrinsicWidth*1.15f)
                    crop=PageCrop(0,w.left,y,w.span,width,height)
                if(detail==null || crop!=desiredCrop)image.draw(canvas)
            }else if(visible>0){
                canvas.drawRect(rect,paper)
                val bitmap=pages.get(page)
                if(bitmap!=null) canvas.drawBitmap(bitmap,null,rect,paint)
                if(page==current && bitmap!=null && book is PdfPages){
                    crop=if(w.span>bitmap.width*1.3f)PageCrop(page,w.left,y,w.span,width,height) else null
                }
                // Budget two partial boundary pages plus one full viewport
                // inside the cache, even on large or very tall displays.
                val viewportLimit=sqrt(2_000_000f*w.span/height).toInt().coerceAtLeast(1)
                val desired=minOf(max(width,w.span.roundToInt()),viewportLimit,
                    sqrt(2_000_000f/w.aspect(page)).toInt().coerceAtLeast(1))
                if(!pending && (bitmap==null || bitmap.width*1.3f<desired && bitmap.width<rasterWidth(desired,w.aspect(page))))
                    request(page,desired)
            }
            page++;y=bottom+w.gap
        }
        refine(crop)
        detail?.let { bitmap ->
            crop?.let {
                canvas.save()
                canvas.clipRect(it.left,it.top,it.left+it.span,it.top+w.pageHeight(it.page))
                rect.set(0f,0f,width.toFloat(),height.toFloat())
                canvas.drawBitmap(bitmap,null,rect,paint)
                canvas.restore()
            }
        }
        if(targetVisible)current=requireNotNull(navigationTarget)
        if(Build.VERSION.SDK_INT>=35 && text!=null){
            var offset=w.top
            for(i in w.first until page){
                rect.set(w.left,offset,w.left+w.span,offset+w.pageHeight(i))
                text?.draw(canvas,i,rect)
                offset=rect.bottom+w.gap
            }
        }
        val percent=(w.zoom*100).roundToInt()
        if(lastPage!=current || percent!=lastPercent){
            lastPage=current;lastPercent=percent
            contentDescription=if(image!=null)"Image, $percent%" else "Page ${current+1} of ${w.pages}, $percent%"
            changed(current,w.pages,w.zoom)
        }
    }

    private fun request(index:Int,desired:Int) {
        pending=true
        scope.launch {
            try {
                val (bitmap,w,h)=withContext(worker){
                    requireNotNull(book).render(index,desired)
                }
                if(!closed){
                    window.measure(index,w,h)
                    pages.put(index,bitmap)
                    if(!painted){ painted=true;ready() }
                    invalidate()
                }
            }catch(e:CancellationException){throw e}
            catch(e:Exception){if(!closed)failed(e)}
            finally {pending=false}
        }
    }
    companion object {
        fun rasterWidth(target:Int,aspect:Float)=minOf(target,3072,sqrt(3_000_000f/aspect).toInt(),(8192/aspect).toInt()).coerceAtLeast(1)
    }
}
