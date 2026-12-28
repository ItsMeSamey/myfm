package dev.myfm

import java.io.File
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class FileGlyphsTest {
    private fun icon(name: String, mime: String? = null) = fileIconId(File(name),false,mime)

    @Test fun specificOfficeFilesAndAliasesHaveDistinctGlyphs() {
        val families = mapOf(
            R.drawable.mdi_file_word to listOf("doc","docx","docm","dotx","odt","ott","rtf"),
            R.drawable.mdi_file_excel to listOf("xls","xlsx","xlsm","xlsb","xltx","ods","csv","tsv"),
            R.drawable.mdi_file_powerpoint to listOf("ppt","pptx","pptm","ppsx","ppsm","potx","odp"))
        val app=RuntimeEnvironment.getApplication()
        for ((glyph,extensions) in families) for (extension in extensions) {
            val file=File("not-on-disk.${extension.uppercase()}")
            assertEquals(file.name,glyph,fileIconId(file,false))
            assertTrue(fileGlyph(app,app.palette(),file,false).intrinsicHeight>0)
        }
        assertEquals(3,families.keys.distinct().size)
        assertEquals(R.drawable.mdi_file_document,icon("book.epub"))
    }

    @Test fun providerContentTypeUsesSpecificGlyphWithoutOpeningOriginal() {
        val powerpoint="application/vnd.openxmlformats-officedocument.presentationml.presentation"
        val word="application/vnd.openxmlformats-officedocument.wordprocessingml.document"
        val excel="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"
        assertEquals(R.drawable.mdi_file_powerpoint,icon("untitled",powerpoint))
        assertEquals(R.drawable.mdi_file_word,icon("untitled",word))
        assertEquals(R.drawable.mdi_file_excel,icon("untitled",excel))
        assertEquals(R.drawable.mdi_file_excel,icon("misleading.docx",excel))
        assertEquals(R.drawable.mdi_file_image,icon("misleading.pptx","image/png"))
        assertEquals(R.drawable.mdi_file_pdf_box,icon("untitled","Application/PDF; charset=binary"))
        assertEquals(R.drawable.mdi_file_video,icon("untitled","video/mp4"))
        assertEquals(R.drawable.mdi_file_music,icon("untitled","audio/flac"))
        assertEquals(R.drawable.mdi_file_powerpoint,icon("untitled","application/vnd.ms-powerpoint.slideshow.macroEnabled.12"))
        assertEquals(R.drawable.mdi_file_word,icon("untitled","application/vnd.oasis.opendocument.text-template"))
        assertEquals(R.drawable.mdi_file_excel,icon("untitled","application/vnd.ms-excel.sheet.binary.macroEnabled.12"))
    }

    @Test fun genericContainerAndUnknownMimeKeepKnownNameAndFolderSemantics() {
        assertEquals(R.drawable.mdi_file_powerpoint,icon("slides.pptx","application/zip"))
        assertEquals(R.drawable.mdi_file_word,icon("report.docm","application/x-ole-storage"))
        assertEquals(R.drawable.mdi_file_excel,icon("sheet.xlsb","application/octet-stream"))
        assertEquals(R.drawable.mdi_file_code,icon("main.rs","text/plain"))
        assertEquals(R.drawable.mdi_file_image,icon("photo.png","text/plain"))
        assertEquals(R.drawable.mdi_file_word,icon("report.docx","application/unknown"))
        assertEquals(R.drawable.mdi_zip_box,icon("unknown","application/zip"))
        assertEquals(R.drawable.mdi_file,icon("unknown","application/octet-stream"))
        assertEquals(folderIcon("Documents"),fileIconId(File("Documents"),true,"image/png"))
    }
}
