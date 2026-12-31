package dev.myfm

import android.app.AlertDialog
import android.content.Intent
import android.graphics.*
import android.graphics.pdf.PdfRenderer
import android.net.Uri
import android.os.*
import android.text.*
import android.view.*
import android.widget.*
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.view.*
import androidx.core.widget.doAfterTextChanged
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.*
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import java.io.*
import java.nio.charset.CharacterCodingException
import kotlin.math.*

/** Non-exported. Only the file browser can authorize in-place local edits. */
class DocumentViewer:ComponentActivity() {
    private val worker=Dispatchers.IO.limitedParallelism(1)
    private val colors by lazy { palette() }
    private fun dp(v:Int)=(v*resources.displayMetrics.density).roundToInt()
    private val source get()=requireNotNull(intent.data)
    private val file get()=source.takeIf { it.scheme=="file" }?.path?.let(::File)
    private val name get()=intent.getStringExtra("name") ?: "Document"
    private lateinit var header:LinearLayout
    private lateinit var body:FrameLayout
    private lateinit var tools:LinearLayout
    private lateinit var busy:ProgressBar
    private var surface:DocumentSurface?=null
    private var loading:Job?=null
    private var signal:CancellationSignal?=null
    // Open, render and close are ordered on the same worker, including a
    // dismissal while the provider is still returning its descriptor.
    private var renderer:PdfRenderer?=null
    private var editor:EditText?=null
    private var saved:EditedText?=null
    private var dirty=false
    private var writing=false
    private var picking=false
    private lateinit var title:TextView
    private var saveButton:View?=null
    private var saveCopy:View?=null
    private var current=0
    private val create=registerForActivityResult(ActivityResultContracts.StartActivityForResult()){ result ->
        picking=false
        if(result.resultCode==RESULT_OK)result.data?.data?.let { save(it) }
    }

    private fun row()=LinearLayout(this).apply{gravity=Gravity.CENTER}
    private fun label(caption:String)=TextView(this).apply {
        setTextColor(colors.ink);textSize=15f;text=caption;gravity=Gravity.CENTER
    }
    private fun LinearLayout.action(icon:Icon,hint:String,click:()->Unit):View =
        iconAction(icon,hint,colors.ink,click).also { addView(it,dp(48),dp(48)) }
    private fun LinearLayout.key(symbol:String,hint:String,click:()->Unit):TextView =
        label(symbol).apply {
            contentDescription=hint;tooltipText=hint
            textSize=20f;isFocusable=true
            indicatePress(colors.ink);setOnClickListener { click() }
        }.also { addView(it,dp(48),dp(48)) }
    private fun View.available(value:Boolean){isEnabled=value;alpha=if(value)1f else .38f}

    override fun onCreate(savedInstanceState:Bundle?){
        super.onCreate(savedInstanceState)
        WindowInsetsControllerCompat(window,window.decorView).apply{
            isAppearanceLightStatusBars=!isDark()
            isAppearanceLightNavigationBars=!isDark()
        }
        val root=row().apply {
            orientation=LinearLayout.VERTICAL
            background=appearance.backdrops.pageBackground(colors)
        }
        ViewCompat.setOnApplyWindowInsetsListener(root){v,insets->
            val inset=insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout() or WindowInsetsCompat.Type.ime())
            v.setPadding(inset.left,inset.top,inset.right,inset.bottom)
            insets
        }
        title=label(name).apply { setSingleLine();ellipsize=TextUtils.TruncateAt.MIDDLE }
        header=row().apply {
            action(Icon.Close,"Close"){leave()}
            addView(title,LinearLayout.LayoutParams(0,-2,1f))
            action(Icon.Share,"Open with"){
                val local=file
                if(local!=null)Preview.external(this@DocumentViewer,local)
                else runCatching {
                    startActivity(Intent.createChooser(Intent(Intent.ACTION_VIEW).setDataAndType(source,intent.type)
                        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION),"Open with"))
                }.onFailure { message("Cannot share this document") }
            }
        }
        root.addView(header)
        body=FrameLayout(this)
        root.addView(body,LinearLayout.LayoutParams(-1,0,1f))
        tools=row()
        root.addView(HorizontalScrollView(this).apply {
            isFillViewport=true;isHorizontalScrollBarEnabled=false;addView(tools)
        },-1,-2)
        busy=ProgressBar(this)
        setContentView(root)
        onBackPressedDispatcher.addCallback { leave() }
        load()
    }

    private fun leave(){
        if(surface?.clearSelection()==true)return
        if(writing){message("Finishing save");return}
        if(!dirty){finish();return}
        AlertDialog.Builder(this).setTitle("Discard unsaved changes?")
            .setNegativeButton("Keep editing",null)
            .setPositiveButton("Discard"){_,_->finish()}.show()
    }
    private fun message(text:String)=Toast.makeText(this,text,Toast.LENGTH_LONG).show()
    private fun retire(){
        surface?.close();surface=null
        loading?.cancel();signal?.cancelProvider();signal=null
        worker.dispatch(kotlin.coroutines.EmptyCoroutineContext) {
            try { renderer?.close() } finally { renderer=null }
        }
    }
    override fun onDestroy(){retire();super.onDestroy()}

    private fun failure(e:Exception){
        if(isFinishing || isDestroyed)return
        retire()
        body.removeAllViews();tools.removeAllViews()
        if(header.childCount>3)header.removeViewAt(3)
        val error=when(e) {
            is CharacterCodingException -> "Unsupported text encoding"
            is SecurityException -> "Access denied or document protected"
            else -> e.message?.takeIf{it.length in 1..120} ?: "Cannot open this document"
        }
        body.addView(LinearLayout(this).apply {
            orientation=LinearLayout.VERTICAL;gravity=Gravity.CENTER
            setPadding(dp(16),0,dp(16),0)
            addView(label(error))
            action(Icon.RestartAlt,"Retry"){load()}
        })
    }

    private fun descriptor(cancel:CancellationSignal):ParcelFileDescriptor =
        file?.let { ParcelFileDescriptor.open(it,ParcelFileDescriptor.MODE_READ_ONLY) }
            ?: contentResolver.openFileDescriptor(source,"r",cancel) ?: error("Document unavailable")

    private fun load(){
        body.removeAllViews()
        body.addView(busy,FrameLayout.LayoutParams(dp(36),dp(36),Gravity.CENTER))
        busy.isVisible=true
        val cancel=CancellationSignal()
        signal=cancel
        loading=lifecycleScope.launch {
            try {
                when(intent.getStringExtra("kind")){
                    "text" -> {
                        val text=withContext(worker){
                            file?.let(EditedText::open) ?: descriptor(cancel).let { fd ->
                                val length=fd.statSize
                                val bytes=ParcelFileDescriptor.AutoCloseInputStream(fd).use(EditedText::read)
                                check(length<0 || length==bytes.size.toLong()){"Incomplete document"}
                                EditedText.decode(bytes)
                            }
                        }
                        edit(text)
                    }
                    "pdf" -> {
                        val document=withContext(worker) {
                            val fd=PdfInput.seekable(descriptor(cancel),cacheDir,cancel)
                            try { PdfRenderer(fd).also { renderer=it } }
                            catch(e:Exception){fd.close();throw e}
                        }
                        check(document.pageCount>0){"No pages"}
                        showDocument(document,null)
                        return@launch
                    }
                    else -> {
                        val (image,region)=withContext(worker){
                            val local=file
                            val receipt=local?.let(LocalFileReceipt::read)
                            var detail:ImageRegion?=null
                            val src=file?.let { ImageDecoder.createSource(it) } ?: ImageDecoder.createSource(contentResolver,source)
                            val decoded=ImageDecoder.decodeDrawable(src){decoder,info,_ ->
                                val w=info.size.width;val h=info.size.height
                                val ratio=minOf(1.0,4096.0/max(w,h),sqrt(8_000_000.0/w/h))
                                if(ratio<1){
                                    decoder.setTargetSize(max(1,(w*ratio).roundToInt()),max(1,(h*ratio).roundToInt()))
                                    if(local!=null && receipt!=null && !info.isAnimated)
                                        detail=ImageRegion.create(local,receipt,w,h)
                                }
                            }
                            decoded to detail
                        }
                        showDocument(null,image)
                        surface?.imageRegion=region
                    }
                }
                busy.isVisible=false
            }catch(e:CancellationException){throw e}
            catch(e:Exception){failure(e)}
        }
    }

    private fun showDocument(pdf:PdfRenderer?,image:android.graphics.drawable.Drawable?){
        val status=label("").apply { textSize=13f;setSingleLine();isFocusable=true }
        var prev:View?=null
        var next:View?=null
        val canvas=DocumentSurface(this,lifecycleScope,worker,pdf?.let(::PdfPages),image,{busy.isVisible=false},{page,total,zoom->
            current=page
            status.text=if(pdf!=null)"${page+1} / $total" else "${(zoom*100).roundToInt()}%"
            prev?.available(page>0);next?.available(page+1<total)
        },::failure)
        if(pdf!=null && Build.VERSION.SDK_INT>=35){
            val selection=canvas.enableSelection(pdf)
            header.action(Icon.ContentCopy,"Select page text"){selection.showPage(current)}
        }
        surface=canvas
        body.addView(canvas,0,FrameLayout.LayoutParams(-1,-1))
        with(tools){
            if(pdf!=null)prev=action(Icon.ArrowBack,"Previous page"){canvas.jump(current-1)}
            key("−","Zoom out"){canvas.scale(.75f)}
            addView(status,dp(72),dp(48))
            if(pdf!=null){
                status.contentDescription="Go to page"
                status.indicatePress(colors.ink)
                status.setOnClickListener {
                    val field=EditText(this@DocumentViewer).apply {
                        inputType=InputType.TYPE_CLASS_NUMBER
                        setText((current+1).toString());selectAll()
                    }
                    val dialog=AlertDialog.Builder(this@DocumentViewer).setTitle("Go to page")
                        .setView(field).setNegativeButton("Cancel",null).setPositiveButton("Go",null).show()
                    dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                        val page=field.text.toString().toIntOrNull()
                        if(page==null || page !in 1..pdf.pageCount)field.error="Enter 1 to ${pdf.pageCount}"
                        else { canvas.jump(page-1);dialog.dismiss() }
                    }
                }
            }
            key("+","Zoom in"){canvas.scale(4f/3f)}
            action(Icon.RestartAlt,if(pdf!=null)"Fit page" else "Fit image"){canvas.fit()}
            if(pdf!=null)next=action(Icon.ArrowBack,"Next page"){canvas.jump(current+1)}.apply{rotation=180f}
        }
    }

    private fun edit(text:EditedText){
        saved=text
        val input=EditText(this).apply {
            setTextColor(colors.ink);textSize=15f;typeface=Typeface.MONOSPACE
            gravity=Gravity.TOP or Gravity.START
            inputType=InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            background=null;setPadding(dp(16),dp(8),dp(16),dp(12))
            contentDescription="Document text";isSaveEnabled=false
            setText(text.value)
            doAfterTextChanged { if(!dirty){dirty=true;updateEditor()} }
        }
        editor=input
        body.addView(input,0,FrameLayout.LayoutParams(-1,-1))
        if(file!=null && intent.getBooleanExtra("editable",false))
            saveButton=tools.action(Icon.Save,"Save"){save(null)}
        saveCopy=tools.action(Icon.ContentCopy,"Save as"){
            if(!picking && !writing){
                picking=true
                try {
                    create.launch(Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                        .setType(intent.type ?: "text/plain").putExtra(Intent.EXTRA_TITLE,name))
                }catch(e:RuntimeException){ picking=false;message("No document provider available") }
            }
        }
        updateEditor()
    }
    private fun updateEditor(){
        title.text=if(dirty)"• $name" else name
        saveButton?.available(dirty && !writing)
        saveCopy?.available(!writing)
        busy.isVisible=writing
    }

    private fun save(destination:Uri?){
        val original=saved ?: return
        if(writing || destination==null && saveButton==null)return
        val value=editor!!.text.toString()
        writing=true;updateEditor()
        lifecycleScope.launch {
            try {
                val result=withContext(worker){
                    if(destination==null)original.save(requireNotNull(file),value){ensureActive()}
                    else {
                        val bytes=original.encode(value)
                        require(destination.scheme=="content" && destination!=source){"Choose a new document"}
                        val resolver=contentResolver
                        fun readBack()=requireNotNull(resolver.openInputStream(destination)).use(EditedText::read)
                        check(readBack().isEmpty()){"Choose an empty document"}
                        ensureActive()
                        requireNotNull(resolver.openOutputStream(destination,"wt")).use { it.write(bytes) }
                        check(readBack().contentEquals(bytes)){"Could not verify saved copy"}
                        null
                    }
                }
                if(result!=null)saved=result
                else {
                    // The exported copy becomes the open document. Never send
                    // subsequent edits to the old source after Save as.
                    intent.setDataAndType(destination,intent.type)
                    intent.putExtra("editable",false)
                    intent.putExtra("name",destination?.lastPathSegment?.substringAfterLast('/') ?: name)
                    saveButton?.let { tools.removeView(it) }
                    saveButton=null
                }
                dirty=editor!!.text.toString()!=value
                setResult(RESULT_OK)
                message(if(result==null)"Saved a copy" else "Saved")
            }catch(e:CancellationException){throw e}
            catch(e:Exception){message(e.message?.takeIf{it.length in 1..120} ?: "Could not save document")}
            finally {writing=false;updateEditor()}
        }
    }
}
