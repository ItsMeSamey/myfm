package dev.myfm

import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.drawable.BitmapDrawable
import android.graphics.drawable.ColorDrawable
import android.graphics.pdf.PdfDocument
import android.net.Uri
import android.widget.ImageView
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import kotlinx.coroutines.*
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.nio.file.Files
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

@RunWith(AndroidJUnit4::class)
class ThumbnailsTest {
    private val context = InstrumentationRegistry.getInstrumentation().targetContext
    private fun File.entry() = Entry(this,isDirectory,length(),lastModified())

    @Test fun decodeReuseAndRecycle() = runBlocking {
        val dir = Files.createTempDirectory(context.cacheDir.toPath(),"thumbs-").toFile()
        val scope = MainScope()
        try {
            val image = dir.resolve("wide.png")
            val source = Bitmap.createBitmap(1200,600,Bitmap.Config.ARGB_8888)
            source.eraseColor(Color.RED)
            image.outputStream().use { assertTrue(source.compress(Bitmap.CompressFormat.PNG,100,it)) }
            val pdf = dir.resolve("page.pdf")
            val doc = PdfDocument()
            try {
                val page = doc.startPage(PdfDocument.PageInfo.Builder(300,400,1).create())
                page.canvas.drawColor(Color.BLUE)
                doc.finishPage(page)
                pdf.outputStream().use { doc.writeTo(it) }
            } finally { doc.close() }
            val office = dir.resolve("page.odt")
            ZipOutputStream(office.outputStream()).use { out ->
                out.putNextEntry(ZipEntry("Thumbnails/thumbnail.png"))
                image.inputStream().use { it.copyTo(out) }
                out.closeEntry()
            }
            val text = dir.resolve("note.txt").apply { writeText("Hello") }
            val uploaded = RemoteEntry(Uri.parse("content://test/file"),"file",false,10,"image/png",0)
            val entry = image.entry()
            val track = dir.resolve("track.mp3")
            InstrumentationRegistry.getInstrumentation().context.assets.open("silent-cover.mp3").use { input ->
                track.outputStream().use { input.copyTo(it) }
            }
            val audio = track.entry()
            val docs = listOf(pdf,office,text,File(context.applicationInfo.sourceDir)).map { it.entry() }
            withContext(Dispatchers.Main) {
                val loader = Thumbnails(context,scope)
                val row = ImageView(context)
                val other = ImageView(context)
                val fallback = ColorDrawable(Color.GRAY)
                suspend fun await() = withTimeout(15000) { scope.coroutineContext.job.children.toList().joinAll() }
                fun bitmap() = (row.drawable as BitmapDrawable).bitmap
                loader.bind(row,entry)
                loader.bind(other,entry)
                loader.bind(other,remote=uploaded)
                await()
                assertNull(other.drawable)
                val first = bitmap()
                assertTrue(first.width in 1..192 && first.width > first.height)
                row.setImageDrawable(fallback)
                loader.bind(row,entry)
                assertSame(first,bitmap())
                loader.bind(row,entry.copy(modified=entry.modified+1))
                await()
                assertNotSame(first,bitmap())
                loader.invalidate()
                loader.bind(row,entry)
                loader.clear(row)
                row.setImageDrawable(fallback)
                await()
                assertSame(fallback,row.drawable)
                loader.bind(row,audio)
                await()
                val cover = bitmap()
                assertTrue(cover.width in 1..192 && cover.width > cover.height)
                row.setImageDrawable(fallback)
                loader.bind(row,audio)
                assertSame(cover,bitmap())
                for (doc in docs) {
                    row.setImageDrawable(fallback)
                    loader.bind(row,doc)
                    await()
                    assertTrue(doc.file.name,row.drawable is BitmapDrawable)
                }
                row.setImageDrawable(fallback)
                loader.bind(row,app=AppUsage("MyFm",context.packageName,1,0,0))
                await()
                assertTrue(row.drawable is BitmapDrawable)
            }
        } finally {
            scope.cancel()
            dir.deleteRecursively()
        }
    }
}
