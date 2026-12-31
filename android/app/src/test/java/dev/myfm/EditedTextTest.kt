package dev.myfm

import org.junit.Assert.*
import org.junit.Test
import java.io.*
import java.nio.charset.CharacterCodingException
import java.nio.file.Files
import java.util.concurrent.CancellationException

class EditedTextTest {
    @Test fun losslessStrictEncodingAndWholeDocumentLimits() {
        for ((bom,charset) in listOf(byteArrayOf() to Charsets.UTF_8,
                byteArrayOf(-17,-69,-65) to Charsets.UTF_8,
                byteArrayOf(-1,-2) to Charsets.UTF_16LE,byteArrayOf(-2,-1) to Charsets.UTF_16BE)) {
            val sample="संकेत\r\n末尾\n😀"
            val original=bom+sample.toByteArray(charset)
            val draft=EditedText.decode(original)
            assertEquals(sample,draft.value)
            assertArrayEquals(original,draft.encode(sample))
            assertArrayEquals(bom+(sample+"!").toByteArray(charset),draft.encode(sample+"!"))
            assertThrows(CharacterCodingException::class.java){draft.encode("\uD800")}
        }
        assertThrows(CharacterCodingException::class.java){EditedText.decode(byteArrayOf(65,-62))}
        assertThrows(IllegalStateException::class.java){EditedText.decode(byteArrayOf(65,0))}
        assertThrows(IllegalStateException::class.java){EditedText.decode(byteArrayOf(-1,-2,0,0))}
        assertEquals("",EditedText.decode(byteArrayOf()).value)
        val max=ByteArray(EditedText.LIMIT){65}
        assertArrayEquals(max,EditedText.read(max.inputStream()))
        assertThrows(IllegalStateException::class.java){EditedText.read((max+1.toByte()).inputStream())}
        assertThrows(IllegalStateException::class.java){EditedText.decode(max).encode("é".repeat(max.size))}
    }

    @Test fun atomicSaveRejectsCancellationSameSizeRewriteReplacementAndSymlink() {
        val dir=Files.createTempDirectory("myfm-text").toFile()
        try {
            val file=dir.resolve("note.txt").apply{writeText("alpha")}
            val draft=EditedText.open(file)
            assertThrows(CancellationException::class.java){draft.save(file,"new"){throw CancellationException()}}
            assertEquals("alpha",file.readText())
            assertEquals(1,dir.listFiles()!!.size)
            val next=draft.save(file,"bravo"){}
            assertEquals("bravo",file.readText())
            val modified=Files.getLastModifiedTime(file.toPath())
            file.writeText("other")
            Files.setLastModifiedTime(file.toPath(),modified)
            assertThrows(IllegalStateException::class.java){next.save(file,"discard"){}}
            assertEquals("other",file.readText())
            val newer=EditedText.open(file)
            val old=dir.resolve("old")
            check(file.renameTo(old))
            file.writeText("other")
            assertThrows(IllegalStateException::class.java){newer.save(file,"discard"){}}
            val link=Files.createSymbolicLink(dir.resolve("link").toPath(),file.toPath()).toFile()
            assertThrows(IllegalStateException::class.java){EditedText.open(link).save(link,"discard"){}}
            assertEquals("other",file.readText())
            val saved=EditedText.open(file).save(file,""){}
            saved.save(file,"final"){}
            assertEquals("final",file.readText())
        } finally {dir.deleteRecursively()}
    }
}
