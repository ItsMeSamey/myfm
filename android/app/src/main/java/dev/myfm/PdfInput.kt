package dev.myfm

import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.io.InputStream
import java.io.OutputStream

/** PdfRenderer takes ownership of a seekable descriptor. Keep regular and
 * proxy descriptors zero-copy. Only a pipe needs a private, unlinked spool. */
internal object PdfInput {
    const val LIMIT=64L*1024*1024
    fun copy(input:InputStream,out:OutputStream,cancel:CancellationSignal,limit:Long=LIMIT) {
        val buffer=ByteArray(64*1024)
        var total=0L
        while(true) {
            cancel.throwIfCanceled()
            val count=input.read(buffer)
            if(count<0)break
            cancel.throwIfCanceled()
            total+=count
            check(count>0 && total<=limit){"Streamed PDF exceeds 64 MiB. Use Open with."}
            out.write(buffer,0,count)
        }
        cancel.throwIfCanceled()
    }

    fun seekable(input:ParcelFileDescriptor,cache:File,cancel:CancellationSignal):ParcelFileDescriptor {
        try {
            cancel.throwIfCanceled()
            try {
                Os.lseek(input.fileDescriptor,0,OsConstants.SEEK_SET)
                return input
            } catch(e:ErrnoException) { if(e.errno!=OsConstants.ESPIPE)throw e }
            val stream=ParcelFileDescriptor.AutoCloseInputStream(input)
            stream.use {
                cancel.setOnCancelListener { runCatching { stream.close() } }
                try {
                    val tmp=File.createTempFile("page-",".pdf",cache)
                    try {
                        val read=ParcelFileDescriptor.open(tmp,ParcelFileDescriptor.MODE_READ_ONLY)
                        try {
                            tmp.outputStream().use { output->
                                // No named private copy survives even a process exit.
                                check(tmp.delete()){"Cannot secure temporary PDF"}
                                copy(stream,output,cancel)
                            }
                            if(input.canDetectErrors())input.checkError()
                            cancel.throwIfCanceled()
                            return read
                        } catch(e:Exception){read.close();throw e}
                    } finally { if(tmp.exists())tmp.delete() }
                } finally { cancel.setOnCancelListener(null) }
            }
        } catch(e:Exception){
            input.close()
            throw e
        }
    }
}
