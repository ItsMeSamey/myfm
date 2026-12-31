package dev.myfm

import android.content.ContentProvider
import android.content.ContentValues
import android.net.Uri
import android.os.ParcelFileDescriptor
import java.io.File

/** Debug instrumentation only. No path supplied by the caller is opened. */
class ViewerFixtureProvider:ContentProvider(){
    override fun onCreate()=true
    override fun getType(uri:Uri)="application/pdf"
    override fun openFile(uri:Uri,mode:String):ParcelFileDescriptor {
        require(mode=="r")
        val source=File(requireNotNull(context).cacheDir,"myfm-owned-asymmetric.pdf")
        if(uri.path=="/seek")return ParcelFileDescriptor.open(source,ParcelFileDescriptor.MODE_READ_ONLY)
        require(uri.path=="/pipe")
        val pair=ParcelFileDescriptor.createReliablePipe()
        Thread {
            try {
                val out=ParcelFileDescriptor.AutoCloseOutputStream(pair[1])
                source.inputStream().use { it.copyTo(out) }
                out.close()
            } catch(e:Exception){runCatching { pair[1].closeWithError("Fixture stream failed") }}
        }.start()
        return pair[0]
    }
    override fun query(uri:Uri,projection:Array<out String>?,selection:String?,args:Array<out String>?,sortOrder:String?)=null
    override fun insert(uri:Uri,values:ContentValues?)=error("read only")
    override fun update(uri:Uri,values:ContentValues?,selection:String?,args:Array<out String>?)=error("read only")
    override fun delete(uri:Uri,selection:String?,args:Array<out String>?)=error("read only")
}
