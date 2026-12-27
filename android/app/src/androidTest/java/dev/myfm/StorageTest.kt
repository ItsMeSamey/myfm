package dev.myfm

import android.graphics.Bitmap
import android.graphics.ImageDecoder
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.atomic.AtomicBoolean
import java.util.zip.ZipEntry

@RunWith(AndroidJUnit4::class)
class StorageTest {
    private fun fixture(test: (File) -> Unit) {
        val cache = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val root = Files.createTempDirectory(cache.toPath(), "myfm-test-").toFile().canonicalFile
        try { test(root) } finally { check(root.deleteRecursively()) }
    }

    @Test fun archives() = fixture { root ->
        val input = root.resolve("sample")
        assertTrue(input.resolve("empty").mkdirs())
        val bytes = ByteArray(131079) { it.toByte() }
        input.resolve("payload.bin").writeBytes(bytes)
        for (format in Archives.writers) {
            val archive = Archives.compress(input, format)
            val tree = ArchiveTree(archive)
            assertEquals(format, File("sample"), tree.list("").single().file)
            val payload = tree.list("sample").single { !it.directory }
            assertEquals(format, File("sample/payload.bin"), payload.file)
            val item = tree.materialize(payload.file.path, root)
            assertArrayEquals(format, bytes, item.readBytes())
            assertEquals(listOf(item), item.parentFile!!.listFiles()!!.toList())
            val folder = tree.materialize("sample", root)
            assertTrue(format, folder.resolve("empty").isDirectory)
            assertArrayEquals(format, bytes, folder.resolve("payload.bin").readBytes())
            val restored = Archives.extract(archive, null).resolve("sample")
            assertNotEquals(input, restored)
            assertTrue(format, restored.resolve("empty").isDirectory)
            assertArrayEquals(format, bytes, restored.resolve("payload.bin").readBytes())
        }
    }

    @Test fun impliedArchiveFoldersAreSelective() = fixture { root ->
        val zip = root.resolve("implied.zip")
        java.util.zip.ZipOutputStream(zip.outputStream()).use { out ->
            for (name in listOf("album/art/photo.jpg", "album2/private.txt", "notes")) {
                out.putNextEntry(ZipEntry(name))
                out.write(name.toByteArray())
                out.closeEntry()
            }
        }
        val tree = ArchiveTree(zip)
        assertEquals(setOf("album","album2","notes"), tree.list("").map { it.file.path }.toSet())
        assertEquals(File("album/art"), tree.list("album").single().file)
        val folder = tree.materialize("album",root)
        assertEquals("album/art/photo.jpg", folder.resolve("art/photo.jpg").readText())
        assertEquals(listOf(folder), folder.parentFile!!.listFiles()!!.toList())
        assertNotEquals(folder,tree.materialize("album",root))
        assertThrows(IllegalStateException::class.java) { tree.materialize("../album",root) }
        zip.appendText("changed")
        assertThrows(IllegalStateException::class.java) { tree.list("") }
    }

    @Test fun appSizes() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        org.junit.Assume.assumeTrue(AppSizes.allowed(context))
        val apps = kotlinx.coroutines.runBlocking { AppSizes.scan(context) }
        assertTrue(apps.any { it.id == context.packageName && it.bytes > 0 })
        assertTrue(apps.all { it.bytes >= it.data + it.cache && it.cache >= 0 })
        assertTrue(apps.zipWithNext().all { (a,b) -> a.bytes >= b.bytes })
    }

    @Test fun apkSelection() {
        val entries = listOf("master", "arm64_v8a", "x86_64", "en").map { ZipEntry("splits/base-$it.apk") }
        val abis = listOf("arm64-v8a", "x86_64")
        assertEquals(listOf(entries[0], entries[1], entries[3]), selectApks(entries, abis))
        val universal = ZipEntry("universal.apk")
        assertEquals(listOf(universal), selectApks(entries + universal, abis))
    }

    @Test fun nativeScan() = fixture { root ->
        val dir = root.resolve("nested")
        assertTrue(dir.mkdir())
        dir.resolve("data").writeBytes(ByteArray(7777))
        val result = JSONObject(Scanner.scan(root.path, AtomicBoolean(false)))
        assertEquals(0, result.getInt("errors"))
        val row = result.getJSONArray("rows").getJSONArray(0)
        assertEquals(dir.name, row.getString(0))
        assertEquals(dir.length() + 7777, row.getLong(1))
        val error = runCatching { Scanner.scan(root.path, AtomicBoolean(true)) }.exceptionOrNull()
        assertTrue(error is IOException && error.message == "Cancelled")
    }

    @Test fun previewTypesAndImageDecode() = fixture { root ->
        val image = root.resolve("pixel.PNG")
        val bitmap = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888)
        image.outputStream().use { assertTrue(bitmap.compress(Bitmap.CompressFormat.PNG, 100, it)) }
        assertEquals("image/png", Preview.mime(image))
        assertEquals(1, ImageDecoder.decodeDrawable(ImageDecoder.createSource(image)).intrinsicWidth)
        for ((ext, mime) in mapOf("txt" to "text/plain", "pdf" to "application/pdf",
            "mp4" to "video/mp4", "mp3" to "audio/mpeg")) {
            assertEquals(mime, Preview.mime(root.resolve("sample.$ext")))
        }
    }

    @Test fun fileOperations() = fixture { root ->
        val source = FileOps.create(root, "source", true)
        val file = FileOps.create(source, "note", false)
        file.writeText("example")
        val renamed = FileOps.rename(file, "note.txt")
        assertFalse(file.exists())
        val dest = FileOps.create(root, "destination", true)
        val copy = FileOps.paste(source, dest, false)
        assertEquals("example", copy.resolve("note.txt").readText())
        val moved = FileOps.paste(renamed, dest, true)
        assertFalse(renamed.exists())
        FileOps.delete(copy)
        assertFalse(copy.exists())
        assertEquals("example", moved.readText())
    }
}
