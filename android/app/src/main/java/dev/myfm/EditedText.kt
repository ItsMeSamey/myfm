package dev.myfm

import java.io.*
import java.nio.ByteBuffer
import java.nio.CharBuffer
import java.nio.charset.Charset
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.*

/** Complete snapshot only. Never let a truncated display become a save source. */
internal class EditedText private constructor(
    val value: String, private val original: ByteArray, private val encoding: Charset,
    private val prefix: Int, private val receipt: LocalFileReceipt?, private val target: File?
) {
    companion object {
        const val LIMIT = 1024 * 1024
        fun read(input: InputStream): ByteArray {
            val bytes = ByteArrayOutputStream()
            val buf = ByteArray(16384)
            while (true) {
                val count = input.read(buf)
                if (count < 0) return bytes.toByteArray()
                check(count > 0 && bytes.size() + count <= LIMIT) { "Text exceeds 1 MiB. Use Open with." }
                bytes.write(buf,0,count)
            }
        }
        fun open(file: File): EditedText {
            // Android aliases /data/user/0 to /data/data. Pin the resolved parent,
            // while retaining the leaf for the no-follow receipt and byte checks.
            val target = File(file.absoluteFile.parentFile!!.canonicalFile,file.name)
            val before = LocalFileReceipt.read(file)
            val bytes = file.inputStream().use(::read)
            check(before == LocalFileReceipt.read(file) && (before == null || bytes.size.toLong() == before.size)) {
                "File changed while opening"
            }
            return decode(bytes,before,target)
        }
        fun decode(bytes: ByteArray, receipt: LocalFileReceipt? = null, target: File? = null): EditedText {
            require(bytes.size <= LIMIT)
            fun starts(vararg prefix: Int) = bytes.size >= prefix.size &&
                prefix.indices.all { (bytes[it].toInt() and 255) == prefix[it] }
            val (encoding,skip) = when {
                starts(255,254,0,0) || starts(0,0,254,255) -> error("Unsupported text encoding")
                starts(239,187,191) -> Charsets.UTF_8 to 3
                starts(255,254) -> Charsets.UTF_16LE to 2
                starts(254,255) -> Charsets.UTF_16BE to 2
                else -> Charsets.UTF_8 to 0
            }
            val text = encoding.newDecoder().decode(ByteBuffer.wrap(bytes,skip,bytes.size-skip)).toString()
            check('\u0000' !in text) { "Binary data. Use Open with." }
            return EditedText(text,bytes,encoding,skip,receipt,target)
        }
    }

    fun encode(text: String): ByteArray {
        require(text.length <= LIMIT && '\u0000' !in text) { "Invalid or oversized text" }
        val data = encoding.newEncoder().encode(CharBuffer.wrap(text))
        check(prefix + data.remaining() <= LIMIT) { "Text exceeds 1 MiB" }
        return ByteArray(prefix + data.remaining()).also {
            original.copyInto(it,0,0,prefix)
            data.get(it,prefix,data.remaining())
        }
    }

    fun save(file: File, text: String, checkActive: () -> Unit): EditedText {
        val bytes = encode(text)
        val destination = checkNotNull(target)
        val path = destination.toPath()
        fun verify() {
            check(receipt != null && file.canonicalFile == destination && !Files.isSymbolicLink(file.toPath()) &&
                LocalFileReceipt.read(destination) == receipt && destination.canWrite() &&
                Files.newInputStream(path,NOFOLLOW_LINKS).use(::read).contentEquals(original)) {
                "Original changed or is read-only. Use Save as."
            }
        }
        verify()
        val permissions = Files.getPosixFilePermissions(path,NOFOLLOW_LINKS)
        val temp = Files.createTempFile(path.parent,".myfm-", ".tmp")
        try {
            FileOutputStream(temp.toFile()).use { out -> out.write(bytes); out.fd.sync() }
            if (Files.getPosixFilePermissions(temp) != permissions) Files.setPosixFilePermissions(temp,permissions)
            verify()
            checkActive()
            Files.move(temp,path,ATOMIC_MOVE,REPLACE_EXISTING)
        } finally { Files.deleteIfExists(temp) }
        return decode(bytes,LocalFileReceipt.read(destination),destination)
    }
}
