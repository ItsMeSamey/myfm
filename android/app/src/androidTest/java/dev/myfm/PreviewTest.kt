package dev.myfm

import android.content.Intent
import android.graphics.Bitmap
import android.graphics.pdf.PdfDocument
import android.os.SystemClock
import android.view.ViewGroup
import android.view.inspector.WindowInspector
import android.graphics.Color
import android.graphics.pdf.PdfRenderer
import android.os.ParcelFileDescriptor
import android.widget.TextView
import android.widget.VideoView
import androidx.core.view.descendants
import androidx.test.filters.SdkSuppress
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Test
import java.io.File
import java.nio.file.Files

@SdkSuppress(minSdkVersion = 29)
class PreviewTest {
    @Test fun renderAndPlay() {
        val runner = InstrumentationRegistry.getInstrumentation()
        val app = runner.targetContext
        val dir = Files.createTempDirectory(app.cacheDir.toPath(),"preview").toFile()
        val activity = runner.startActivitySync(Intent(app,MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
        try {
            val text = File(dir,"note.txt").apply { writeText("preview fixture") }
            val image = File(dir,"photo.png")
            image.outputStream().use { Bitmap.createBitmap(88,66,Bitmap.Config.ARGB_8888)
                .compress(Bitmap.CompressFormat.PNG,100,it) }
            val pdf = File(dir,"page.pdf")
            val doc = PdfDocument()
            try {
                for ((i,color) in listOf(Color.RED,Color.BLUE,Color.GREEN).withIndex()) {
                    val p=doc.startPage(PdfDocument.PageInfo.Builder(if(i==1)192 else 96,96,i+1).create())
                    p.canvas.drawColor(color)
                    doc.finishPage(p)
                }
                pdf.outputStream().use(doc::writeTo)
            } finally { doc.close() }
            PdfRenderer(ParcelFileDescriptor.open(pdf,ParcelFileDescriptor.MODE_READ_ONLY)).use { renderer ->
                val pages=PdfPages(renderer)
                check(pages.count==3)
                for(i in listOf(2,0,1,0)) {
                    val rendered=pages.render(i,480).bitmap
                    check(rendered.height==if(i==1)240 else 480)
                    check(rendered.getPixel(10,10)==listOf(Color.RED,Color.BLUE,Color.GREEN)[i])
                    rendered.recycle()
                }
            }
            val media = listOf("silent.mp4","silent.m4a").map { name ->
                File(dir,name).apply {
                    runner.context.assets.open(name).use { src -> outputStream().use { src.copyTo(it) } }
                }
            }
            for (file in listOf(text,image,pdf) + media) {
                runner.runOnMainSync { Preview.open(activity,file) }
                val until = SystemClock.uptimeMillis() + 5000
                var success = false
                while (!success && SystemClock.uptimeMillis() < until) {
                    SystemClock.sleep(80)
                    runner.runOnMainSync {
                        val views = WindowInspector.getGlobalWindowViews().filterIsInstance<ViewGroup>()
                            .flatMap { it.descendants.toList() }
                        val close = views.firstOrNull { it.contentDescription == "Close" } ?: return@runOnMainSync
                        success = when (file) {
                            text -> views.any { it is TextView && it.text.contains("preview fixture") }
                            image -> views.filterIsInstance<DocumentSurface>().any { it.window.aspect(0)==.75f }
                            pdf -> views.filterIsInstance<DocumentSurface>().any { it.window.pages==3 && it.window.measured(0) }
                            else -> views.any { it is VideoView && it.isPlaying && it.currentPosition > 0 }
                        }
                        if(success && (file==image || file==pdf)) {
                            val surface=views.filterIsInstance<DocumentSurface>().single()
                            check(views.first { it.contentDescription=="Zoom in" }.performClick())
                            check(surface.window.zoom>1f)
                            check(views.first { it.contentDescription==if(file==image)"Fit image" else "Fit page" }.performClick())
                            check(surface.window.zoom<=1f)
                        }
                        if (success) close.performClick()
                    }
                }
                check(success) { "Failed to display ${file.name}" }
                runner.waitForIdleSync()
            }
        } finally {
            runner.runOnMainSync { activity.finish() }
            dir.deleteRecursively()
        }
    }
}
